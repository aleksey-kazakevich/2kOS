#include <Syscall/Internal.h>
#include <Lib/String.h>
#include <Scheduler.h>
#include <Io/StdErr.h>
#include <SpinLock.h>
#include <PerCpu.h>
#include <Signal.h>
#include <Return.h>

#include <Drivers/Com.h>

/* ============================================================================
 * rt_sigaction
 * ========================================================================== */
UINT64 SysRtSigactionHandler(UINT64 Signum, UINT64 ActPtr,
                             UINT64 OldActPtr, UINT64 Sigsetsize) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Sigsetsize != 8) return SYSCALL_ERR(EINVAL);
    INT Sig = (INT)Signum;
    if (Sig < 1 || Sig > SIG_MAX) return SYSCALL_ERR(EINVAL);
    if (Sig == SIGKILL || Sig == SIGSTOP) return SYSCALL_ERR(EINVAL);

    UINTPTR F = SpinLockAcquireIrq(&Cur->SigLock);
    SigAction *Act = &Cur->SigActions[Sig - 1];

    /* Return old action if requested */
    if (OldActPtr && IsUserPointer((VOID *)OldActPtr)) {
        UserSigAction UOld;
        MemSet(&UOld, 0, sizeof(UOld));
        UOld.SaHandler  = Act->Handler;
        UOld.SaFlags    = Act->Flags;
        UOld.SaRestorer = Act->Restorer;
        UOld.SaMask[0]  = Act->Mask;
        if (SyscallCopyToUser((VOID *)OldActPtr, &UOld, sizeof(UOld)) != 0) {
            SpinLockReleaseIrq(&Cur->SigLock, F);
            return SYSCALL_ERR(EFAULT);
        }
    }

    /* Set new action if provided */
    if (ActPtr && IsUserPointer((VOID *)ActPtr)) {
        UserSigAction UNew;
        if (SyscallCopyFromUser(&UNew, (CONST VOID *)ActPtr, sizeof(UNew)) != 0) {
            SpinLockReleaseIrq(&Cur->SigLock, F);
            return SYSCALL_ERR(EFAULT);
        }
        Act->Handler  = UNew.SaHandler;
        Act->Flags    = UNew.SaFlags;
        Act->Restorer = (UNew.SaFlags & SA_RESTORER) ? UNew.SaRestorer : 0;
if (ComGetDefault()) {
    ComPrintf(ComGetDefault(),
        "sigaction: sig=%u handler=0x%llx flags=0x%llx restorer=0x%llx\n",
        Sig, Act->Handler, Act->Flags, Act->Restorer);
}
		if (Act->Restorer != 0 && Act->Restorer < 0x400000) {
    		StdErrPrintf("sigaction: WARNING restorer=0x%llX looks invalid\n", 
                 		Act->Restorer);
		}
        Act->Mask     = UNew.SaMask[0];
    }

    SpinLockReleaseIrq(&Cur->SigLock, F);
    return 0;
}

#include <Io/StdOut.h>

/* ============================================================================
 * rt_sigprocmask
 * ========================================================================== */
UINT64 SysRtSigprocmaskHandler(UINT64 How, UINT64 SetPtr,
                               UINT64 OldSetPtr, UINT64 Sigsetsize) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Sigsetsize != 8) return SYSCALL_ERR(EINVAL);
    
    StdOutPrintf("sigprocmask: how=%llu setptr=0x%llx oldsetptr=0x%llx\n",
                 How, SetPtr, OldSetPtr);
    
    UINTPTR F = SpinLockAcquireIrq(&Cur->SigLock);
    UINT64 OldMask = Cur->SigBlocked[0];
    
    if (OldSetPtr && IsUserPointer((VOID *)OldSetPtr)) {
        UINT64 Out[1] = { OldMask };
        if (SyscallCopyToUser((VOID *)OldSetPtr, Out, 8) != 0) {
            SpinLockReleaseIrq(&Cur->SigLock, F);
            return SYSCALL_ERR(EFAULT);
        }
    }
    
    if (SetPtr && IsUserPointer((VOID *)SetPtr)) {
        UINT64 NewMask[1] = {0};
        if (SyscallCopyFromUser(NewMask, (CONST VOID *)SetPtr, 8) != 0) {
            SpinLockReleaseIrq(&Cur->SigLock, F);
            return SYSCALL_ERR(EFAULT);
        }
        switch ((INT)How) {
        case 0: /* SIG_BLOCK */
            Cur->SigBlocked[0] |= NewMask[0];
            break;
        case 1: /* SIG_UNBLOCK */
            Cur->SigBlocked[0] &= ~NewMask[0];
            break;
        case 2: /* SIG_SETMASK */
            Cur->SigBlocked[0] = NewMask[0];
            break;
        default:
            SpinLockReleaseIrq(&Cur->SigLock, F);
            return SYSCALL_ERR(EINVAL);
        }
        Cur->SigBlocked[0] |= ((UINT64)1 << (SIGKILL - 1)) |
                               ((UINT64)1 << (SIGSTOP - 1));
        StdOutPrintf("sigprocmask: new_blocked=0x%llx\n", Cur->SigBlocked[0]);
    }
    SpinLockReleaseIrq(&Cur->SigLock, F);
    return 0;
}

/* ============================================================================
 * rt_sigreturn — restore context from signal frame
 * ========================================================================== */
UINT64 SysRtSigreturnHandler(VOID) {
    Task *Cur = GetCurrentTask();
    PerCpu *Self = GetPerCpu();
    if (!Cur || !Cur->IsUser || !Self || !Self->SyscallFrame)
        return SYSCALL_ERR(EFAULT);

    InterruptFrame *Frame = (InterruptFrame *)(VOID *)Self->SyscallFrame;
    
    UINT64 FrameRsp = Frame->RSP - 8;
    
    if (!IsUserPointer((VOID *)FrameRsp))
        return SYSCALL_ERR(EFAULT);

    RtSigFrame Sf;
    if (SyscallCopyFromUser(&Sf, (CONST VOID *)FrameRsp, sizeof(Sf)) != 0)
        return SYSCALL_ERR(EFAULT);

    UINTPTR F = SpinLockAcquireIrq(&Cur->SigLock);
    Cur->SigBlocked[0] = Sf.Uc.SigMask[0] |
        ((UINT64)1 << (SIGKILL - 1)) | ((UINT64)1 << (SIGSTOP - 1));
    SpinLockReleaseIrq(&Cur->SigLock, F);

    UINT64 *G = Sf.Uc.GRegs;
    Frame->R8 = G[0];   Frame->R9  = G[1];
    Frame->R10 = G[2];  Frame->R11 = G[3];
    Frame->R12 = G[4];  Frame->R13 = G[5];
    Frame->R14 = G[6];  Frame->R15 = G[7];
    Frame->RDI = G[8];  Frame->RSI = G[9];
    Frame->RBP = G[10]; Frame->RBX = G[11];
    Frame->RDX = G[12]; Frame->RCX = G[14];
    Frame->RSP = G[15];
    Frame->RIP = G[16];
    Frame->RFLAGS = G[17] | 0x200;
    Frame->CS = USER_CS;
    Frame->SS = USER_SS;
    return G[13];
}

/* ============================================================================
 * kill / tkill
 * ========================================================================== */
UINT64 SysKillHandler(UINT64 Pid, UINT64 SigNum) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    INT Sig = (INT)SigNum;
    INT TargetPid = (INT)Pid;
    /* kill(0, sig) -> send to process group (we have no groups yet -> self) */
    if (TargetPid == 0) TargetPid = Cur->Pid;
    if (TargetPid < -1) TargetPid = -TargetPid;  /* pgrp -> treat as pid */
    if (Sig == 0) return SignalSend(TargetPid, 0, 0, Cur->Pid) == SUCCESS ? 0 : SYSCALL_ERR(ESRCH);
    if (Sig < 1 || Sig > SIG_MAX) return SYSCALL_ERR(EINVAL);
    INT Rc = SignalSend(TargetPid, Sig, 0, Cur->Pid);
    if (Rc != SUCCESS) return SYSCALL_ERR(ESRCH);
    return 0;
}

UINT64 SysRtSigpendingHandler(UINT64 SetPtr, UINT64 Sigsetsize) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Sigsetsize != 8) return SYSCALL_ERR(EINVAL);
    if (!IsUserPointer((VOID *)SetPtr)) return SYSCALL_ERR(EFAULT);
    UINTPTR F = SpinLockAcquireIrq(&Cur->SigLock);
    UINT64 Pending = Cur->SigPending[0];
    SpinLockReleaseIrq(&Cur->SigLock, F);
    if (SyscallCopyToUser((VOID *)SetPtr, &Pending, 8) != 0)
        return SYSCALL_ERR(EFAULT);
    return 0;
}