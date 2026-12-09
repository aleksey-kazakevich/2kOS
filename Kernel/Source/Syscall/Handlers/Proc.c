#include <Syscall/Internal.h>
#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Fs/FdTable.h>
#include <Scheduler.h>
#include <SpinLock.h>
#include <Asm/Io.h>
#include <PerCpu.h>
#include <Fatal.h>
#include <User.h>

EXTERN(SpinLock, GSchedLock);
extern VOLATILE INT NextPid;
EXTERN(UINT32, GCpuCount);
EXTERN(BOOL, RqDelLocked(PerCpu *P, Task *T));
EXTERN(VOID, RqAddLocked(PerCpu *P, Task *T));
EXTERN(VOID, LinkGlobalRingLocked(Task *T));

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
    Task *Cur = GetCurrentTask();
    if (Cur) {
        Cur->Regs = (TaskFrame *)RegsPtr;
    }
}

INT CloneProcessCOW(Task *Parent) {
    if (!Parent || !Parent->IsUser) return -EPERM;

    /* 1. Clone page tables with COW */
    UINT64 *ChildRoot = PagingCreateUserAddressSpace();
    if (!ChildRoot) return -ENOMEM;

    INT Rc = PagingCloneUserCOW(Parent->PageTable, ChildRoot);
    if (Rc != SUCCESS) {
        PagingDestroyUserAddressSpace(ChildRoot);
        return Rc;
    }

    /* 2. Allocate task structure */
    Task *Child = (Task *)MemoryAllocateAligned(sizeof(Task), 16);
    if (!Child) {
        PagingDestroyUserAddressSpace(ChildRoot);
        return -ENOMEM;
    }
    MemSet(Child, 0, sizeof(Task));

    /* 3. Initialize clean FPU state for child */
    {
        UINT8 *ParentFpuBackup = (UINT8 *)MemoryAllocateAligned(512, 16);
        if (!ParentFpuBackup) {
            PagingDestroyUserAddressSpace(ChildRoot);
            MemoryFreeAligned(Child);
            return -ENOMEM;
        }

        UINT32 Mxcsr = 0x1F80;

        asm VOLATILE ("fxsave (%0)" : : "r"(ParentFpuBackup) : "memory");
        
        asm VOLATILE ("fninit");
        asm VOLATILE ("ldmxcsr %0" :: "m"(Mxcsr));
        asm VOLATILE ("fxsave (%0)" : : "r"(Child->FpuState) : "memory");
        asm VOLATILE ("fxrstor (%0)" : : "r"(ParentFpuBackup) : "memory");
        
        MemoryFreeAligned(ParentFpuBackup);
    }

    UINT8 *ParentFpuBackup = (UINT8 *)MemoryAllocateAligned(512, 16);
    if (!ParentFpuBackup) {
        MemoryFreeAligned(Child->FpuState);
        PagingDestroyUserAddressSpace(ChildRoot);
        MemoryFreeAligned(Child);
        return -ENOMEM;
    }

    UINT32 Mxcsr = 0x1F80;
    asm VOLATILE ("fxsave (%0)" : : "r"(ParentFpuBackup) : "memory");
    asm VOLATILE ("fninit");
    asm VOLATILE ("ldmxcsr %0" :: "m"(Mxcsr));
    asm VOLATILE ("fxsave (%0)" : : "r"(Child->FpuState) : "memory");
    asm VOLATILE ("fxrstor (%0)" : : "r"(ParentFpuBackup) : "memory");
    MemoryFreeAligned(ParentFpuBackup);

    /* 4. Kernel stack */
    USIZE KSize = 0;
    VOID *KStack = AllocKernelStack(KSTACK_SIZE, &KSize);
    if (!KStack) {
        MemoryFreeAligned(Child->FpuState);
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

    /* 5. Credentials */
    Child->Uid = Parent->Uid; Child->Gid = Parent->Gid;
    Child->Euid = Parent->Euid; Child->Egid = Parent->Egid;
    Child->Suid = Parent->Suid; Child->Sgid = Parent->Sgid;
    Child->GroupCount = Parent->GroupCount;
    for (UINT32 I = 0; I < Parent->GroupCount && I < USER_MAX_GROUPS_PER_TASK; I++) {
        Child->Groups[I] = Parent->Groups[I];
    }

    /* 6. Scheduling */
    Child->Nice = Parent->Nice;
    Child->Weight = Parent->Weight;
    Child->Vruntime = Parent->Vruntime;
    Child->CpuAffinity = Parent->CpuAffinity;

    /* 7. I/O channels */
    if (Parent->StdoutObj) { Child->StdoutObj = Parent->StdoutObj; KObjRef(Child->StdoutObj); }
    if (Parent->StderrObj) { Child->StderrObj = Parent->StderrObj; KObjRef(Child->StderrObj); }
    if (Parent->StdwarnObj) { Child->StdwarnObj = Parent->StdwarnObj; KObjRef(Child->StdwarnObj); }
    if (Parent->StdinObj) { Child->StdinObj = Parent->StdinObj; KObjRef(Child->StdinObj); }

    /* 8. Duplicate file descriptor table */
    FdTableInit(&Child->Fds);
    for (UINT32 I = 0; I < FD_MAX; I++) {
        FdEntry *E = FdGet(&Parent->Fds, I);
        if (!E || E->Kind == FD_KIND_FREE) continue;
        if (I < FD_FIRST_USER) {
            Child->Fds.Entries[I] = *E;
            Child->Fds.Count++;
            if (E->Kind == FD_KIND_VFS) {
                if (E->File) VfsInodeRef(E->File->FInode);
            } else if (E->Kind == FD_KIND_KOBJ) {
                KObjRef(E->Obj);
            }
        } else {
            if (E->Kind == FD_KIND_VFS) {
                if (E->File) VfsInodeRef(E->File->FInode);
                VfsFile *NF = (VfsFile *)MemoryAllocate(sizeof(VfsFile));
                if (!NF) {
                    if (E->File) VfsInodeUnref(E->File->FInode);
                    continue;
                }
                *NF = *E->File;
                NF->FPos = E->File->FPos;
                INT Rc2 = FdInstallVfs(&Child->Fds, NF, E->Flags);
                if (Rc2 < 0) VfsClose(NF);
            } else if (E->Kind == FD_KIND_KOBJ) {
                KObjRef(E->Obj);
                INT Rc2 = FdInstallKObj(&Child->Fds, E->Obj, E->Flags);
                if (Rc2 < 0) KObjUnref(E->Obj);
            }
        }
    }

    /* 9. Copy parent's task frame */
    if (!Parent->Regs) {
        COMLOG("[FORK] ERROR: Parent->Regs is NULL for PID %d", Parent->Pid);
        PagingDestroyUserAddressSpace(ChildRoot);
        MemoryFreeAligned(Child->FpuState);
        MemoryFreeAligned(Child);
        return -EFAULT;
    }
    
    UINT64 CTop = ((UINT64)KStack + KSize) & ~0xFULL;
    #define SYSCALL_FRAME_RESERVE 256
    UINT64 *Dst = (UINT64 *)(CTop - SYSCALL_FRAME_RESERVE - sizeof(TaskFrame));
    
    CONST UINT64 *Src = (CONST UINT64 *)Parent->Regs;
    
    COMLOG("[FORK DEBUG] Parent PID=%d, Parent->Regs=%p", 
             Parent->Pid, (void*)Parent->Regs);
    COMLOG("[FORK DEBUG] Parent RIP=0x%llX, RSP=0x%llX", 
             Src[15], Src[18]);  /* RIP и RSP в TaskFrame */
    
    for (UINT32 I = 0; I < 20; I++) {
        Dst[I] = Src[I];
    }
    
    Dst[14] = 0;  /* Rax = 0 */
    
    if (Dst[18] >= 0xFFFF800000000000ULL) {
        COMLOG("[FORK] ERROR: Invalid child RIP=0x%llX", Dst[15]);
        PagingDestroyUserAddressSpace(ChildRoot);
        MemoryFreeAligned(Child->FpuState);
        MemoryFreeAligned(Child);
        return -EFAULT;
    }
    
    Child->Regs = (TaskFrame *)Dst;
    Child->ChildNext = Parent->ChildList;
    Parent->ChildList = Child;

    /* 10. Add to scheduler */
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

    INT Pid = CloneProcessCOW(Parent);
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

    INT Pid = CloneProcessCOW(Parent);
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
            SpinLockReleaseIrq(&GSchedLock, F);
            return SYSCALL_ERR(ECHILD);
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
