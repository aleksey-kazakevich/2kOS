#include <Syscall/Internal.h>
#include <Network/Socket.h>
#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Fs/FdTable.h>
#include <Scheduler.h>
#include <SpinLock.h>
#include <Fs/Pipe.h>
#include <Asm/Io.h>
#include <PerCpu.h>
#include <Fatal.h>
#include <User.h>
#include <Elf.h>
#include <Env.h>

EXTERN(SpinLock, GSchedLock);
extern VOLATILE INT NextPid;
EXTERN(UINT32, GCpuCount);
EXTERN(BOOL, RqDelLocked(PerCpu *P, Task *T));
EXTERN(VOID, RqAddLocked(PerCpu *P, Task *T));
EXTERN(VOID, LinkGlobalRingLocked(Task *T));
EXTERN(VOID, FreeKernelStack(VOID *Virt, USIZE Size));

/* ============================================================================
 * exit / getpid / getppid / setpgid / getgroups / setgroups
 * ========================================================================== */

UINT64 SysExitHandler(UINT64 Code) {
    TaskExit((INT)Code);
    return 0;
}

UINT64 SysGetPidHandler(VOID) {
    Task *Current = GetCurrentTask();
    if (!Current) return SYSCALL_ERR(ESRCH);
    return (UINT64)Current->Pid;
}

UINT64 SysGetPpidHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    return (UINT64)Cur->ParentPid;
}

UINT64 SysSetPgidHandler(UINT64 Pid, UINT64 Pgid) {
    /*
     * We do not have process groups yet. Accept only the no-op form
     * (Pid, Pgid) that glibc/musl call at shell startup.
     */
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    if (Pid != 0 && (INT)Pid != Cur->Pid) return SYSCALL_ERR(ESRCH);
    (VOID)Pgid;
    return 0;
}

UINT64 SysGetGroupsHandler(UINT64 Size, UINT64 ListPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    if (!Cur->IsUser) return SYSCALL_ERR(EPERM);

    UINT32 Count = Cur->GroupCount;
    if (Size == 0) return (UINT64)Count;
    if (ListPtr == 0) return SYSCALL_ERR(EFAULT);
    if (Size < Count) return SYSCALL_ERR(EINVAL);
    if (!IsUserPointer((VOID *)ListPtr)) return SYSCALL_ERR(EFAULT);

    UINT32 Temp[USER_MAX_GROUPS_PER_TASK];
    for (UINT32 I = 0; I < Count; I++) Temp[I] = Cur->Groups[I];

    USIZE Bytes = (USIZE)Count * sizeof(UINT32);
    if (SyscallCopyToUser((VOID *)ListPtr, Temp, Bytes) != 0) {
        return SYSCALL_ERR(EFAULT);
    }
    return (UINT64)Count;
}

UINT64 SysSetGroupsHandler(UINT64 Size, UINT64 ListPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    if (Cur->Euid != 0) return SYSCALL_ERR(EPERM);

    if (Size > USER_MAX_GROUPS_PER_TASK) return SYSCALL_ERR(EINVAL);

    if (Size > 0) {
        if (ListPtr == 0) return SYSCALL_ERR(EFAULT);
        if (!IsUserPointer((VOID *)ListPtr)) return SYSCALL_ERR(EFAULT);

        UINT32 Temp[USER_MAX_GROUPS_PER_TASK];
        USIZE Bytes = (USIZE)Size * sizeof(UINT32);
        if (SyscallCopyFromUser(Temp, (CONST VOID *)ListPtr, Bytes) != 0) {
            return SYSCALL_ERR(EFAULT);
        }
        for (UINT32 I = 0; I < Size; I++) Cur->Groups[I] = Temp[I];
    }
    Cur->GroupCount = (UINT32)Size;
    return 0;
}

#define CLONE_VM       0x00000100
#define CLONE_FS       0x00000200
#define CLONE_FILES    0x00000400
#define CLONE_SIGHAND  0x00000800
#define CLONE_THREAD   0x00010000

VOID UpdateCurrentTaskRegs(VOID *RegsPtr) {
    PerCpu *Self = GetPerCpu();
    if (Self) {
        Self->SyscallFrame = (TaskFrame *)RegsPtr;
    }
}

INT CloneProcessDeep(Task *Parent) {
    if (!Parent || !Parent->IsUser) return -EPERM;

    PerCpu *Self = GetPerCpu();
    if (!Self || !Self->SyscallFrame) return -EPERM;
    InterruptFrame Snap;
    UINTPTR Fi = SaveFlags();
    LocalInterruptsDisable();
    Snap = *(InterruptFrame *)Self->SyscallFrame;
    RestoreFlags(Fi);

    UINT64 *ChildRoot = PagingCreateUserAddressSpace();
    if (!ChildRoot) return -ENOMEM;
    INT Rc = PagingCloneUserDeep(Parent->PageTable, ChildRoot);
    if (Rc != SUCCESS) {
        PagingDestroyUserAddressSpace(ChildRoot);
        return (Rc == NO_MEMORY) ? -ENOMEM : -EIO;
    }

    Task *Child = (Task *)MemoryAllocateAligned(sizeof(Task), 16);
    if (!Child) { PagingDestroyUserAddressSpace(ChildRoot); return -ENOMEM; }
    MemSet(Child, 0, sizeof(Task));
    MemCpy(Child->FpuState, Parent->FpuState, sizeof(Child->FpuState));

    USIZE KSize = 0;
    VOID *KStack = AllocKernelStack(KSTACK_SIZE, &KSize);
    if (!KStack) {
        MemoryFreeAligned(Child);
        PagingDestroyUserAddressSpace(ChildRoot);
        return -ENOMEM;
    }

    Child->Pid = (INT)__sync_fetch_and_add(&NextPid, 1);
    Child->ParentPid = Parent->Pid;
    Child->State = TASK_READY;
    Child->KernelStack = KStack;
    Child->KernelStackSize = KSize;
    Child->PageTable = ChildRoot;
    Child->IsUser = TRUE;
    Child->FsBase = Parent->FsBase;
    StrnCpy(Child->Name, Parent->Name, sizeof(Child->Name) - 1);

    Child->Uid = Parent->Uid;   Child->Gid  = Parent->Gid;
    Child->Euid = Parent->Euid; Child->Egid = Parent->Egid;
    Child->Suid = Parent->Suid; Child->Sgid = Parent->Sgid;
    Child->GroupCount = Parent->GroupCount;
    for (UINT32 I = 0; I < Parent->GroupCount && I < USER_MAX_GROUPS_PER_TASK; I++)
        Child->Groups[I] = Parent->Groups[I];

    Child->Nice = Parent->Nice;
    Child->Weight = Parent->Weight;
    Child->Vruntime = Parent->Vruntime;
    Child->CpuAffinity = Parent->CpuAffinity;

    if (Parent->StdoutObj)  { Child->StdoutObj  = Parent->StdoutObj;  KObjRef(Child->StdoutObj); }
    if (Parent->StderrObj)  { Child->StderrObj  = Parent->StderrObj;  KObjRef(Child->StderrObj); }
    if (Parent->StdwarnObj) { Child->StdwarnObj = Parent->StdwarnObj; KObjRef(Child->StdwarnObj); }
    if (Parent->StdinObj)   { Child->StdinObj   = Parent->StdinObj;   KObjRef(Child->StdinObj); }

    Child->Cwd = Parent->Cwd;
    if (Child->Cwd) VfsInodeRef(Child->Cwd);

    SignalInitTask(Child);

    FdTableInit(&Child->Fds);
    for (UINT32 I = 0; I < FD_MAX; I++) {
        FdEntry *E = FdGet(&Parent->Fds, I);
        if (!E) continue;
        FdEntry *NE = &Child->Fds.Entries[I];
        NE->Kind = E->Kind;
        NE->Flags = E->Flags;
        NE->Offset = E->Offset;
        NE->RefCount = 1;
        switch (E->Kind) {
        case FD_KIND_VFS: {
            VfsFile *NF = (VfsFile *)MemoryAllocate(sizeof(VfsFile));
            if (!NF) { NE->Kind = FD_KIND_FREE; continue; }
            *NF = *E->File;
            VfsInodeRef(NF->FInode);
            NE->File = NF;
            break;
        }
        case FD_KIND_KOBJ:
            KObjRef(E->Obj);
            NE->Obj = E->Obj;
            break;
        case FD_KIND_PIPE: {
            PipeEnd *PE = PipeEndCreate(E->PipeEnd->P, E->PipeEnd->IsReader);
            if (!PE) { NE->Kind = FD_KIND_FREE; continue; }
            NE->PipeEnd = PE;
            break;
        }
        case FD_KIND_SOCKET:
            SocketRef(E->Sock);
            NE->Sock = E->Sock;
            break;
        default:
            NE->Kind = FD_KIND_FREE;
            continue;
        }
        Child->Fds.Count++;
    }

    UINT64 CTop = ((UINT64)KStack + KSize) & ~0xFULL;
#define SYSCALL_FRAME_RESERVE 256
    TaskFrame *T = (TaskFrame *)(CTop - SYSCALL_FRAME_RESERVE - sizeof(TaskFrame));
    T->Rax = 0;
    T->Rcx = Snap.RCX;  T->Rdx = Snap.RDX;  T->Rbx = Snap.RBX;
    T->Rbp = Snap.RBP;  T->Rsi = Snap.RSI;  T->Rdi = Snap.RDI;
    T->R8  = Snap.R8;   T->R9  = Snap.R9;   T->R10 = Snap.R10;
    T->R11 = Snap.R11;  T->R12 = Snap.R12;  T->R13 = Snap.R13;
    T->R14 = Snap.R14;  T->R15 = Snap.R15;
    T->Rip    = Snap.RIP;
    T->Cs     = Snap.CS;
    T->Rflags = Snap.RFLAGS;
    T->Rsp    = Snap.RSP;
    T->Ss     = Snap.SS;
    Child->Regs = T;

    Child->ChildNext = Parent->ChildList;
    Child->ChildPrev = NULLPTR;
    if (Parent->ChildList) Parent->ChildList->ChildPrev = Child;
    Parent->ChildList = Child;

    UINTPTR F = SpinLockAcquireIrq(&GSchedLock);
    LinkGlobalRingLocked(Child);
    SpinLockReleaseIrq(&GSchedLock, F);

    INT TargetCpu = SchedPickCpuForTask(Child);
    PerCpu *P = PerCpuGetByIndex((UINT32)TargetCpu);
    if (!P) P = PerCpuGetByIndex(0);
    F = SpinLockAcquireIrq(&P->RunQueueLock);
    RqAddLocked(P, Child);
    SpinLockReleaseIrq(&P->RunQueueLock, F);

    return Child->Pid;
}

UINT64 SysForkHandler(VOID) {
    Task *Parent = GetCurrentTask();
    if (!Parent || !Parent->IsUser) return SYSCALL_ERR(EPERM);
    
    INT Pid = CloneProcessDeep(Parent);
    if (Pid < 0) return SYSCALL_ERR((UINT64)(-Pid));
    return (UINT64)Pid;
}

UINT64 SysCloneHandler(UINT64 Flags, UINT64 ChildStack,
                       UINT64 ParentTid, UINT64 ChildTid, UINT64 Tls) {
    /* We only support the fork-style clone (no CLONE_VM / CLONE_THREAD). */
    if (Flags & (CLONE_VM | CLONE_THREAD)) return SYSCALL_ERR(ENOSYS);
    (VOID)ChildStack;
    (VOID)ParentTid;
    (VOID)ChildTid;

    Task *Parent = GetCurrentTask();
    if (!Parent || !Parent->IsUser) return SYSCALL_ERR(EPERM);

    INT Pid = CloneProcessDeep(Parent);
    if (Pid < 0) return SYSCALL_ERR((UINT64)(-Pid));

    /* TLS: musl sets CLONE_SETTLS with a user pointer. */
    if (Tls) {
        Parent->FsBase = Tls;            /* child inherits it in CloneProcessCOW */
        /* Child already copied FsBase from Parent before we changed it? No:
         * the child was created before this line. Fix it now by walking. */
        extern Task *TaskRing;
        UINTPTR F = SpinLockAcquireIrq(&GSchedLock);
        Task *It = TaskRing->Next;
        do {
            if (It->Pid == Pid) { It->FsBase = Tls; break; }
            It = It->Next;
        } while (It != TaskRing->Next);
        SpinLockReleaseIrq(&GSchedLock, F);
    }

    return (UINT64)Pid;
}

UINT64 SysWait4Handler(UINT64 Pid, UINT64 StatusPtr, UINT64 Options, UINT64 RusagePtr) {
    (VOID)RusagePtr;
    
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ECHILD);
    
    INT TargetPid = (INT)Pid;
    
    for (;;) {
        Task *Zombie = NULLPTR;
        UINTPTR F = SpinLockAcquireIrq(&GSchedLock);
        
        Task *C = Cur->ChildList;
        while (C) {
            if (C->State == TASK_ZOMBIE &&
                (TargetPid <= 0 || C->Pid == TargetPid)) {
                Zombie = C;
                break;
            }
            C = C->ChildNext;
        }
        
        if (Zombie) {
            /* Reap zombie */
            INT ZPid = Zombie->Pid;
            INT ZStatus = Zombie->ExitCode;
            
            /* Unlink from parent's child list */
            if (Zombie->ChildPrev) Zombie->ChildPrev->ChildNext = Zombie->ChildNext;
            else Cur->ChildList = Zombie->ChildNext;
            if (Zombie->ChildNext) Zombie->ChildNext->ChildPrev = Zombie->ChildPrev;
            
            SpinLockReleaseIrq(&GSchedLock, F);
            
            /* Write status to user in Linux format: (exit_code << 8) | signal */
	    if (StatusPtr) {
    		UINT32 LinuxStatus = ((UINT32)ZStatus << 8) & 0xFF00;
    		if (SyscallCopyToUser((VOID *)(UINTPTR)StatusPtr,
                          &LinuxStatus, sizeof(LinuxStatus)) != 0) {
        	    FreeTaskResources(Zombie);
        	    return SYSCALL_ERR(EFAULT);
    		}
	    }
            
            /* Free zombie resources */
            FreeTaskResources(Zombie);
            
            return (UINT64)ZPid;
        }
        
        /* No zombie found */
        if ((INT)Options & WNOHANG) {
            /* Check if there's at least one matching child (alive or zombie).
             * If yes → return 0 (child exists but hasn't exited yet).
             * If no  → return -ECHILD (no such child at all). */
            BOOL HasChild = FALSE;
            Task *C = Cur->ChildList;
            while (C) {
                if (TargetPid <= 0 || C->Pid == TargetPid) {
                    HasChild = TRUE;
                    break;
                }
                C = C->ChildNext;
            }
            SpinLockReleaseIrq(&GSchedLock, F);
            if (HasChild) return 0;          /* child alive, WNOHANG → 0 */
            return SYSCALL_ERR(ECHILD);      /* no such child at all */
        }
        
        /* Block until child exits */
        SpinLockReleaseIrq(&GSchedLock, F);
        TaskBlock();
    }
}

UINT64 SysArchPrctlHandler(UINT64 Code, UINT64 Addr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    switch (Code) {
    case 0x1002:   /* ARCH_SET_FS */
        if (Addr >= 0x00007FFFFFFFFFFFULL) return SYSCALL_ERR(EPERM);
        Cur->FsBase = Addr;
        WriteMSR(0xC0000100, Addr);
        return 0;
    case 0x1003:   /* ARCH_GET_FS */
        if (SyscallCopyToUser((VOID *)Addr, &Cur->FsBase,
                              sizeof(UINT64)) != 0)
            return SYSCALL_ERR(EFAULT);
        return 0;
    case 0x1001:   /* ARCH_SET_GS */
    case 0x1004:   /* ARCH_GET_GS */
        return SYSCALL_ERR(ENOSYS);
    default:
        return SYSCALL_ERR(EINVAL);
    }
}

UINT64 SysSetTidAddrHandler(UINT64 Ptr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    (VOID)Ptr;
    return (UINT64)Cur->Pid;
}

UINT64 SysFutexHandler(UINT64 Uaddr, UINT64 Op, UINT64 Val,
                       UINT64 Timeout, UINT64 Uaddr2, UINT64 Val3) {
    (VOID)Uaddr; (VOID)Val; (VOID)Timeout; (VOID)Uaddr2; (VOID)Val3;

    /* Single-threaded: FUTEX_WAIT returns EAGAIN, FUTEX_WAKE returns 0. */
    UINT32 Cmd = (UINT32)(Op & 0x7F);
    switch (Cmd) {
    case 0:  /* FUTEX_WAIT */
    case 9:  /* FUTEX_WAIT_BITSET */
        return SYSCALL_ERR(EAGAIN);
    case 1:  /* FUTEX_WAKE */
    case 10: /* FUTEX_WAKE_BITSET */
        return 0;
    default:
        return SYSCALL_ERR(ENOSYS);
    }
}

UINT64 SysExitGroupHandler(UINT64 Code) {
    /* Single-threaded model: exit_group == exit. */
    TaskExit((INT)Code);
    return 0;
}

UINT64 SysExecveHandler(UINT64 PathPtr, UINT64 ArgvPtr, UINT64 EnvPtr) {
    (VOID)EnvPtr;
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                               Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    /* Resolve path through PATH */
    CHAR Resolved[PATH_MAX];
    if (EnvResolveExec(Path, Resolved, sizeof(Resolved)) != SUCCESS) {
        /* Try as absolute path */
        StrnCpy(Resolved, Path, sizeof(Resolved) - 1);
    }

    /* Read argv from user */
    CONST CHAR *ArgV[32];
    INT ArgC = 0;
    UINT64 *UserArgv = (UINT64 *)(UINTPTR)ArgvPtr;
    if (UserArgv) {
        for (INT I = 0; I < 31; I++) {
            UINT64 Ptr = 0;
            if (SyscallCopyFromUser(&Ptr, &UserArgv[I], 8) != 0) break;
            if (Ptr == 0) break;
            CHAR Buf[256];
            if (SyscallCopyStringFromUserBounded((CONST CHAR *)(UINTPTR)Ptr,
                                                  Buf, sizeof(Buf)) != 0) break;
            ArgV[ArgC] = StrDup(Buf);
            ArgC++;
        }
    }
    if (ArgC == 0) {
        ArgV[0] = StrDup(Resolved);
        ArgC = 1;
    }

    /* Load ELF */
    UINT64 *Pml4 = NULLPTR;
    UINT64 Entry = 0, Sp = 0, HeapStart = 0;

    /* Check if it's a module reference */
    if (StrnCmp(Resolved, "module:", 7) == 0) {
        Rc = ElfLoadFromModule(Resolved + 7, &Pml4, &Entry, &Sp, &HeapStart,
                               ArgC, ArgV);
    } else {
        VfsFile *File = NULLPTR;
        Rc = VfsOpen(VfsCurrentDir, Resolved, VFS_O_READ, &File);
        if (Rc == SUCCESS) {
            Rc = ElfLoadFromFile(File, &Pml4, &Entry, &Sp, &HeapStart,
                                 ArgC, ArgV);
            VfsClose(File);
        }
    }

    for (INT I = 0; I < ArgC; I++) MemoryFree((VOID *)ArgV[I]);

    if (Rc != SUCCESS) return SYSCALL_ERR(ENOENT);

    /* Replace current task's address space */
    if (Cur->PageTable) PagingDestroyUserAddressSpace(Cur->PageTable);
    Cur->PageTable = Pml4;
    Cur->BrkStart = Cur->BrkCurrent = HeapStart;

    /* Reset registers to entry point */
    TaskFrame *Frame = Cur->Regs;
    Frame->Rip = Entry;
    Frame->Rsp = Sp;
    Frame->Rdi = (UINT64)ArgC;
    Frame->Rsi = 0; /* argv pointer is on the stack */

    /* execve never returns on success */
    return 0;
}

UINT64 SysPauseHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    /*
     * Block until a signal wakes us up.
     *
     * SignalSendToTask() calls TaskWakeup() which sets
     * Cur->State = TASK_READY and puts us back on the runqueue.
     * When the scheduler picks us up again, TaskBlock() returns,
     * we return -EINTR to userspace, and SignalCheckAndDeliver
     * (in SyscallHandler.asm) delivers the pending signal before
     * we actually resume user code.
     */
    Cur->State = TASK_BLOCKED;
    TaskBlock();

    return SYSCALL_ERR(EINTR);
}
