#include <Mem/PhysAlloc.h>
#include <Mem/Allocator.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Interrupt.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Return.h>
#include <Signal.h>
#include <Errno.h>

#include <Drivers/Com.h>

/* ============================================================================
 * Init / free
 * ========================================================================== */
VOID SignalInitTask(Task *T) {
    if (!T) return;
    MemSet(T->SigPending, 0, sizeof(T->SigPending));
    MemSet(T->SigBlocked, 0, sizeof(T->SigBlocked));
    MemSet(T->SigActions, 0, sizeof(T->SigActions));
    T->SigQueue = NULLPTR;
    SpinLockInit(&T->SigLock);
    /* SIGKILL and SIGSTOP cannot be caught/blocked */
    T->SigBlocked[0] |= ((UINT64)1 << (SIGKILL - 1)) |
                         ((UINT64)1 << (SIGSTOP - 1));
}

VOID SignalFreeTask(Task *T) {
    if (!T) return;
    SigPending *P = T->SigQueue;
    while (P) {
        SigPending *Next = P->Next;
        MemoryFree(P);
        P = Next;
    }
    T->SigQueue = NULLPTR;
}

/* ============================================================================
 * Helpers
 * ========================================================================== */
STATIC INLINE BOOL SigIsFatal(INT Sig) {
    switch (Sig) {
    case SIGKILL: case SIGSEGV: case SIGBUS:
    case SIGILL:  case SIGFPE:  case SIGABRT:
    case SIGTRAP: case SIGSYS:
        return TRUE;
    }
    return FALSE;
}

STATIC SigPending *SigAlloc(INT Sig, INT Code, UINT32 SenderPid) {
    SigPending *P = (SigPending *)MemoryAllocate(sizeof(SigPending));
    if (!P) return NULLPTR;
    P->Sig = Sig;
    P->Code = Code;
    P->SenderPid = SenderPid;
    P->Next = NULLPTR;
    return P;
}

STATIC VOID SigQueueAppend(Task *T, SigPending *P) {
    if (!T->SigQueue) {
        T->SigQueue = P;
    } else {
        SigPending *Last = T->SigQueue;
        while (Last->Next) Last = Last->Next;
        Last->Next = P;
    }
}

/* ============================================================================
 * Send
 * ========================================================================== */
INT SignalSendToTask(Task *T, INT Sig, INT Code, UINT32 SenderPid) {
    if (!T || Sig < 1 || Sig > SIG_MAX) return INCORRECT_VALUE;
    
    /* SIGKILL/SIGSTOP bypass handlers and masks */
    if (Sig == SIGKILL || Sig == SIGSTOP) {
        UINTPTR F = SpinLockAcquireIrq(&T->SigLock);
        T->SigPending[0] |= (UINT64)1 << (Sig - 1);
        SpinLockReleaseIrq(&T->SigLock, F);
        if (T->State == TASK_BLOCKED) TaskWakeup(T);
        return SUCCESS;
    }
    
    /* Check if ignored */
    UINTPTR F = SpinLockAcquireIrq(&T->SigLock);
    if (T->SigActions[Sig - 1].Handler == SIG_IGN) {
        SpinLockReleaseIrq(&T->SigLock, F);
        return SUCCESS;
    }
    
    /* Add to pending bitmap */
    T->SigPending[0] |= (UINT64)1 << (Sig - 1);
    
    /* Queue siginfo for SA_SIGINFO handlers */
    if (T->SigActions[Sig - 1].Flags & SA_SIGINFO) {
        SigPending *P = SigAlloc(Sig, Code, SenderPid);
        if (P) SigQueueAppend(T, P);
    }
    SpinLockReleaseIrq(&T->SigLock, F);
    
    if (T->State == TASK_BLOCKED) TaskWakeup(T);
    return SUCCESS;
}

INT SignalSend(INT Pid, INT Sig, INT Code, UINT32 SenderPid) {
    if (Sig < 0 || Sig > SIG_MAX) return INCORRECT_VALUE;
    
    if (Sig == 0) {
        /* Null signal: just check if process exists */
        Task *T = NULLPTR;
        UINTPTR F = SpinLockAcquireIrq(&GSchedLock);
        if (TaskRing) {
            Task *It = TaskRing->Next;
            do {
                if (It->Pid == Pid) { T = It; break; }
                It = It->Next;
            } while (It != TaskRing->Next);
        }
        SpinLockReleaseIrq(&GSchedLock, F);
        return T ? SUCCESS : INCORRECT_VALUE;
    }
    
    UINTPTR F = SpinLockAcquireIrq(&GSchedLock);
    Task *T = NULLPTR;
    if (TaskRing) {
        Task *It = TaskRing->Next;
        do {
            if (It->Pid == Pid) { T = It; break; }
            It = It->Next;
        } while (It != TaskRing->Next);
    }
    SpinLockReleaseIrq(&GSchedLock, F);
    
    if (!T) return INCORRECT_VALUE;
    return SignalSendToTask(T, Sig, Code, SenderPid);
}

/* ============================================================================
 * Delivery — called from syscall return path
 *
 * Builds a signal frame on the user stack and adjusts RIP/RSP/args
 * so that the next IRETQ jumps to the handler.
 * ========================================================================== */
BOOL SignalHasPending(Task *T) {
    if (!T || !T->IsUser) return FALSE;
    UINTPTR F = SpinLockAcquireIrq(&T->SigLock);
    UINT64 Deliverable = T->SigPending[0] & ~T->SigBlocked[0];
    SpinLockReleaseIrq(&T->SigLock, F);
    return Deliverable != 0;
}

INT SignalDeliver(Task *T, InterruptFrame *Frame,
                  UINT64 *OutRsp, UINT64 *OutRip,
                  UINT64 *OutRdi, UINT64 *OutRsi, UINT64 *OutRdx) {
    if (!T || !T->IsUser || !Frame) return INCORRECT_VALUE;
    
    UINTPTR F = SpinLockAcquireIrq(&T->SigLock);
    UINT64 Deliverable = T->SigPending[0] & ~T->SigBlocked[0];
    if (Deliverable == 0) {
        SpinLockReleaseIrq(&T->SigLock, F);
        return NOT_FOUND;
    }
    
    INT Sig = 1;
    for (; Sig <= SIG_MAX; Sig++) {
        if (Deliverable & ((UINT64)1 << (Sig - 1))) break;
    }
    if (Sig > SIG_MAX) {
        SpinLockReleaseIrq(&T->SigLock, F);
        return NOT_FOUND;
    }
    
    T->SigPending[0] &= ~((UINT64)1 << (Sig - 1));
    SigAction Act = T->SigActions[Sig - 1];
    UINT64 OldMask = T->SigBlocked[0];
    SpinLockReleaseIrq(&T->SigLock, F);
    
    if (Act.Handler == SIG_DFL) {
        if (SigIsFatal(Sig)) {
            SchedulerKill(T->Pid);
            return INCORRECT_VALUE;
        }
        if (Sig == SIGCHLD || Sig == SIGURG || Sig == SIGWINCH) {
            return NOT_FOUND;
        }
        SchedulerKill(T->Pid);
        return INCORRECT_VALUE;
    }
    if (Act.Handler == SIG_IGN) return NOT_FOUND;
    
    UINT64 UserRsp = Frame->RSP;
    if (UserRsp < USER_CODE_VADDR || UserRsp >= USER_STACK_TOP) {
        StdErrPrintf("signal: invalid user RSP 0x%llX\n", UserRsp);
        return INCORRECT_VALUE;
    }

    USIZE FrameSize = sizeof(RtSigFrame);
    UINT64 NewRsp = (UserRsp - FrameSize - 128) & ~0xFULL;
    UINT64 PageAddr = NewRsp & ~(UINT64)(PAGE_SIZE - 1);

    BOOL PageWasMapped = FALSE;
    PagingLookupResult R = PagingLookupVirtEx(T->PageTable, PageAddr);
    if (!R.Present) {
        VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
        if (!Phys) return NO_MEMORY;
        MemSet((VOID *)PhysToVirt((UINT64)Phys), 0, PAGE_SIZE);
        UINT64 Flags = PTE_PRESENT | PTE_WRITABLE | PTE_USER;
        if (PagingMapPage(T->PageTable, PageAddr, (UINT64)Phys, Flags) != SUCCESS) {
            PhysAllocFreePage(PhysAllocGet(), Phys);
            return NO_MEMORY;
        }
        PageWasMapped = TRUE;
    }

    VOID *FrameVirt = PagingUserVirtToPtr(T->PageTable, NewRsp);
    if (!FrameVirt) return NO_MEMORY;

    RtSigFrame *SigFrame = (RtSigFrame *)FrameVirt;
    MemSet(SigFrame, 0, sizeof(*SigFrame));

	if (Act.Restorer != 0) {
		SigFrame->Pretcode = Act.Restorer;
	} else if (PageWasMapped) {
		SigFrame->Pretcode = NewRsp + sizeof(RtSigFrame);
		UINT8 *Tramp = (UINT8 *)SigFrame + sizeof(RtSigFrame);
		Tramp[0] = 0xB8; Tramp[1] = 15; Tramp[2] = 0; Tramp[3] = 0; Tramp[4] = 0;
		Tramp[5] = 0x0F; Tramp[6] = 0x05;   /* mov eax,15; syscall */
	} else {
		PagingLookupResult R2 = PagingLookupVirtEx(T->PageTable, PageAddr);
		if (R2.Present && !(R2.Flags & PTE_NO_EXEC)) {
		    SigFrame->Pretcode = NewRsp + sizeof(RtSigFrame);
		    UINT8 *Tramp = (UINT8 *)SigFrame + sizeof(RtSigFrame);
		    Tramp[0] = 0xB8; Tramp[1] = 15; Tramp[2] = 0; Tramp[3] = 0; Tramp[4] = 0;
		    Tramp[5] = 0x0F; Tramp[6] = 0x05;
		} else {
		    StdWarnPrintf("signal: no SA_RESTORER and stack is NX, cannot deliver\n");
		    return INCORRECT_VALUE;
		}
	}

    SigFrame->Uc.SigMask[0] = OldMask;

    UINT64 *G = SigFrame->Uc.GRegs;
    G[0]  = Frame->R8;   G[1]  = Frame->R9;
    G[2]  = Frame->R10;  G[3]  = Frame->R11;
    G[4]  = Frame->R12;  G[5]  = Frame->R13;
    G[6]  = Frame->R14;  G[7]  = Frame->R15;
    G[8]  = Frame->RDI;  G[9]  = Frame->RSI;
    G[10] = Frame->RBP;  G[11] = Frame->RBX;
    G[12] = Frame->RDX;  G[13] = Frame->RAX;
    G[14] = Frame->RCX;  G[15] = UserRsp;
    G[16] = Frame->RIP;  G[17] = Frame->RFLAGS;
    G[18] = Frame->CS;   G[19] = Frame->SS;

    SigFrame->Info.SiSigno = Sig;

    *OutRsp = NewRsp;
    *OutRip = Act.Handler;
    *OutRdi = (UINT64)Sig;
    *OutRsi = (Act.Flags & SA_SIGINFO)
              ? NewRsp + OffsetOf(RtSigFrame, Info) : 0;
    *OutRdx = NewRsp + OffsetOf(RtSigFrame, Uc);

if (ComGetDefault()) {
    ComPrintf(ComGetDefault(), 
        "signal: deliver sig=%u handler=0x%llx restorer=0x%llx "
        "flags=0x%llx pretcode=0x%llx new_rip=0x%llx new_rsp=0x%llx "
        "page_was_mapped=%u\n",
        Sig, Act.Handler, Act.Restorer, Act.Flags,
        SigFrame->Pretcode, *OutRip, *OutRsp, PageWasMapped);
}

    return SUCCESS;
}

/*
 * SignalCheckAndDeliver — called from SyscallHandler.asm
 * FramePtr points to the beginning of InterruptFrame (R15 field)
 */
VOID SignalCheckAndDeliver(VOID *FramePtr) {
    if (!FramePtr) return;
    
    InterruptFrame *Frame = (InterruptFrame *)FramePtr;
    Task *Cur = GetCurrentTask();
    
    if (!Cur || !Cur->IsUser) return;
    if (!SignalHasPending(Cur)) return;

    UINT64 NewRsp = 0;
    UINT64 NewRip = 0;
    UINT64 Arg1 = 0, Arg2 = 0, Arg3 = 0;

    INT Rc = SignalDeliver(Cur, Frame, &NewRsp, &NewRip, &Arg1, &Arg2, &Arg3);
if (ComGetDefault()) {
    ComPrintf(ComGetDefault(),
        "signal: check_and_deliver rc=%d new_rip=0x%llx new_rsp=0x%llx "
        "frame_rip=0x%llx frame_rsp=0x%llx\n",
        Rc, NewRip, NewRsp, Frame->RIP, Frame->RSP);
}
    if (Rc == SUCCESS && NewRip != 0 && NewRsp != 0) {
        Frame->RIP   = NewRip;
        Frame->RSP   = NewRsp;
        Frame->RDI   = Arg1;
        Frame->RSI   = Arg2;
        Frame->RDX   = Arg3;
        Frame->RAX   = (UINT64)(INT64)-EINTR;
    } else if (Rc == SUCCESS) {
        StdErrPrintf("signal: delivery produced NULL RIP/RSP\n");
    }
}