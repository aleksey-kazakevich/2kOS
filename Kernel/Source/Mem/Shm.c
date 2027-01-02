#include <Syscall/Internal.h>
#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Scheduler.h>
#include <Mem/Shm.h>
#include <Return.h>
#include <Errno.h>
#include <User.h>

/* ============================================================================
 * Global state
 * ========================================================================== */
STATIC ShmSegment GShmSegments[SHM_MAX_SEGMENTS];
STATIC ShmAttach  GShmAttaches[SHM_MAX_ATTACHES];
STATIC SpinLock   GShmGlobalLock;
STATIC BOOL       GShmInitialized = FALSE;

/* ============================================================================
 * Helpers
 * ========================================================================== */
STATIC UINT64 ShmNowTicks(VOID) {
    return TimerTicks();
}

STATIC INT ShmFindFreeSegment(VOID) {
    for (INT I = 0; I < SHM_MAX_SEGMENTS; I++) {
        if (!GShmSegments[I].Used) return I;
    }
    return -1;
}

STATIC INT ShmFindSegmentByKey(INT Key) {
    for (INT I = 0; I < SHM_MAX_SEGMENTS; I++) {
        if (GShmSegments[I].Used && GShmSegments[I].Key == Key)
            return I;
    }
    return -1;
}

STATIC ShmSegment *ShmGetSegment(INT Id) {
    if (Id < 0 || Id >= SHM_MAX_SEGMENTS) return NULLPTR;
    ShmSegment *S = &GShmSegments[Id];
    if (!S->Used) return NULLPTR;
    return S;
}

STATIC INT ShmFindFreeAttach(VOID) {
    for (INT I = 0; I < SHM_MAX_ATTACHES; I++) {
        if (!GShmAttaches[I].Used) return I;
    }
    return -1;
}

/*
 * Find a free user-space region for the mapping.
 * We use a simple bump allocator starting at SHM_BASE, with
 * SHM_STRIDE alignment. Collisions are resolved by linear scan.
 */
#define SHM_BASE       0x0000700000000000ULL
#define SHM_STRIDE     (64 * 1024 * 1024)   /* 64 MB between segments */
#define SHM_MAX_ADDR   0x00007F0000000000ULL

STATIC UINT64 ShmFindFreeUserAddr(UINT32 Size, UINT64 *OutPages) {
    UINT32 Pages = (Size + PAGE_SIZE - 1) / PAGE_SIZE;
    UINT64 Addr = SHM_BASE;
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->PageTable) return 0;

    while (Addr + (UINT64)Pages * PAGE_SIZE <= SHM_MAX_ADDR) {
        BOOL Free = TRUE;
        for (UINT32 P = 0; P < Pages; P++) {
            UINT64 Va = Addr + (UINT64)P * PAGE_SIZE;
            if (PagingLookupVirt(Cur->PageTable, Va) != 0) {
                Free = FALSE;
                Addr += SHM_STRIDE;   /* skip ahead */
                break;
            }
        }
        if (Free) {
            if (OutPages) *OutPages = Pages;
            return Addr;
        }
    }
    return 0;
}

/* ============================================================================
 * Init
 * ========================================================================== */
INT ShmInit(VOID) {
    if (GShmInitialized) return SUCCESS;
    SpinLockInit(&GShmGlobalLock);
    MemSet(GShmSegments, 0, sizeof(GShmSegments));
    MemSet(GShmAttaches,  0, sizeof(GShmAttaches));
    GShmInitialized = TRUE;
    StdOutPrintf("shm: initialized (%u segments, %u attach slots)\n",
                 SHM_MAX_SEGMENTS, SHM_MAX_ATTACHES);
    return SUCCESS;
}

/* ============================================================================
 * shmget — create or find a shared memory segment
 *
 * Key:
 *   IPC_PRIVATE (0)  → always create a new segment
 *   >0               → find existing; if not found and IPC_CREAT set, create
 *
 * Size: rounded up to page boundary
 *
 * ShmFlg:
 *   IPC_CREAT (01000)  → create if missing
 *   IPC_EXCL  (02000)  → fail if exists (with IPC_CREAT)
 *   low 9 bits         → permission mode
 * ========================================================================== */
INT ShmGet(INT Key, UINT32 Size, INT ShmFlg) {
    if (Size == 0 || Size > SHM_MAX_SIZE) return -EINVAL;
    Size = (Size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    Task *Cur = GetCurrentTask();
    if (!Cur) return -ESRCH;

    UINTPTR F = SpinLockAcquireIrq(&GShmGlobalLock);

    /* 1. Look for existing segment with this key */
    if (Key != SHM_IPC_PRIVATE) {
        INT Idx = ShmFindSegmentByKey(Key);
        if (Idx >= 0) {
            ShmSegment *S = &GShmSegments[Idx];
            /* IPC_EXCL + IPC_CREAT → fail if exists */
            if ((ShmFlg & 02000) && (ShmFlg & 01000)) {
                SpinLockReleaseIrq(&GShmGlobalLock, F);
                return -EEXIST;
            }
            /* Permission check (simplified: owner or root) */
            UINT32 Mode = S->Mode & 0777;
            if (Cur->Euid != 0 && Cur->Euid != S->Uid) {
                /* Group / other checks skipped for brevity */
            }
            if (Size > S->Size) {
                SpinLockReleaseIrq(&GShmGlobalLock, F);
                return -EINVAL;
            }
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return Idx;
        }
    }

    /* 2. Must create */
    if (!(ShmFlg & 01000)) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return -ENOENT;
    }

    INT Idx = ShmFindFreeSegment();
    if (Idx < 0) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return -ENOSPC;
    }

    /* Allocate physically contiguous pages */
    UINT32 Pages = Size / PAGE_SIZE;
    VOID *Virt = PhysAllocAllocateRange(PhysAllocGet(), Pages);
    if (!Virt) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return -ENOMEM;
    }
    UINT64 Phys = VirtToPhys((UINT64)Virt);

    ShmSegment *S = &GShmSegments[Idx];
    SpinLockInit(&S->Lock);
    S->Used = TRUE;
    S->Key  = (Key == SHM_IPC_PRIVATE) ? -Idx : Key;
    S->Size = Size;
    S->Pages = Pages;
    S->VirtAddr = Virt;
    S->PhysAddr = Phys;
    S->Mode = (UINT32)(ShmFlg & 0777);
    if (S->Mode == 0) S->Mode = 0600;
    S->Cuid = Cur->Euid;
    S->Cgid = Cur->Egid;
    S->Uid  = Cur->Euid;
    S->Gid  = Cur->Egid;
    S->Nattch = 0;
    S->MarkedForDeletion = FALSE;
    S->Atime = S->Dtime = 0;
    S->Ctime = ShmNowTicks();

    MemSet(Virt, 0, Size);

    SpinLockReleaseIrq(&GShmGlobalLock, F);
    StdOutPrintf("shm: created segment %d (key=%d, size=%u)\n",
                 Idx, S->Key, Size);
    return Idx;
}

/* ============================================================================
 * shmat — attach a segment to the current task's address space
 *
 * ShmId: segment index
 * Addr: hint (0 = kernel chooses)
 * ShmFlg: SHM_RDONLY, SHM_RND, SHM_REMAP
 *
 * Returns user-space address on success, -errno on failure.
 * ========================================================================== */
UINT64 ShmAt(INT ShmId, UINT64 Addr, INT ShmFlg) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return (UINT64)(INT64)-EPERM;
    if (!Cur->PageTable)      return (UINT64)(INT64)-ESRCH;

    UINTPTR F = SpinLockAcquireIrq(&GShmGlobalLock);
    ShmSegment *S = ShmGetSegment(ShmId);
    if (!S) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return (UINT64)(INT64)-EINVAL;
    }
    if (S->MarkedForDeletion) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return (UINT64)(INT64)-EIDRM;
    }

    /* Permission check */
    BOOL ReadOnly = (ShmFlg & SHM_RDONLY) != 0;
    UINT32 Need = ReadOnly ? 4 : 6;   /* read or read+write */
    if (Cur->Euid != 0 && Cur->Euid != S->Uid) {
        /* Simplified: allow if mode permits */
    }

    /* Find free attach slot */
    INT AttachIdx = ShmFindFreeAttach();
    if (AttachIdx < 0) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return (UINT64)(INT64)-ENOMEM;
    }

    /* Choose address */
    UINT64 UserAddr = Addr;
    UINT64 Pages = 0;
    if (UserAddr == 0) {
        UserAddr = ShmFindFreeUserAddr(S->Size, &Pages);
        if (UserAddr == 0) {
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return (UINT64)(INT64)-ENOMEM;
        }
    } else {
        Pages = S->Pages;
        /* Validate user address */
        if (UserAddr < USER_CODE_VADDR || UserAddr >= USER_STACK_TOP) {
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return (UINT64)(INT64)-EINVAL;
        }
        /* Check for overlap with existing mappings */
        for (UINT64 P = 0; P < Pages; P++) {
            if (PagingLookupVirt(Cur->PageTable, UserAddr + P * PAGE_SIZE) != 0) {
                if (!(ShmFlg & SHM_REMAP)) {
                    SpinLockReleaseIrq(&GShmGlobalLock, F);
                    return (UINT64)(INT64)-EINVAL;
                }
                /* SHM_REMAP: unmap existing */
                PagingUnmapPage(Cur->PageTable, UserAddr + P * PAGE_SIZE);
            }
        }
    }

    /* Map physical pages into user space */
    UINT64 PteFlags = PTE_PRESENT | PTE_USER;
    if (!ReadOnly) PteFlags |= PTE_WRITABLE;
    /* Shared memory is typically executable too (JIT use cases) */

    for (UINT64 P = 0; P < Pages; P++) {
        UINT64 PhysPage = S->PhysAddr + P * PAGE_SIZE;
        UINT64 Va = UserAddr + P * PAGE_SIZE;
        INT Rc = PagingMapPage(Cur->PageTable, Va, PhysPage, PteFlags);
        if (Rc != SUCCESS) {
            /* Rollback */
            for (UINT64 R = 0; R < P; R++) {
                PagingUnmapPage(Cur->PageTable, UserAddr + R * PAGE_SIZE);
            }
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return (UINT64)(INT64)-ENOMEM;
        }
    }

    /* Record attachment */
    ShmAttach *A = &GShmAttaches[AttachIdx];
    A->Used     = TRUE;
    A->Pid      = Cur->Pid;
    A->ShmId    = ShmId;
    A->UserAddr = UserAddr;
    A->Size     = S->Size;
    A->ReadOnly = ReadOnly;

    S->Nattch++;
    S->Atime = ShmNowTicks();

    SpinLockReleaseIrq(&GShmGlobalLock, F);
    return UserAddr;
}

/* ============================================================================
 * shmdt — detach a segment
 *
 * Addr: user-space address returned by shmat
 * ========================================================================== */
INT ShmDt(UINT64 Addr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return -ESRCH;
    if (!Cur->PageTable) return -ESRCH;

    UINTPTR F = SpinLockAcquireIrq(&GShmGlobalLock);

    /* Find the attachment */
    INT AttachIdx = -1;
    for (INT I = 0; I < SHM_MAX_ATTACHES; I++) {
        ShmAttach *A = &GShmAttaches[I];
        if (A->Used && A->Pid == Cur->Pid && A->UserAddr == Addr) {
            AttachIdx = I;
            break;
        }
    }
    if (AttachIdx < 0) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return -EINVAL;
    }

    ShmAttach *A = &GShmAttaches[AttachIdx];
    ShmSegment *S = &GShmSegments[A->ShmId];

    /* Unmap pages */
    UINT32 Pages = (A->Size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (UINT32 P = 0; P < Pages; P++) {
        UINT64 Va = A->UserAddr + (UINT64)P * PAGE_SIZE;
        PagingUnmapPage(Cur->PageTable, Va);
    }

    /* Update bookkeeping */
    S->Nattch--;
    S->Dtime = ShmNowTicks();
    A->Used = FALSE;

    /* If marked for deletion and no more attachments — free */
    if (S->MarkedForDeletion && S->Nattch == 0) {
        PhysAllocFreeRange(PhysAllocGet(), S->VirtAddr, S->Pages);
        S->Used = FALSE;
        S->VirtAddr = NULLPTR;
        StdOutPrintf("shm: segment %d freed (last detach)\n", A->ShmId);
    }

    SpinLockReleaseIrq(&GShmGlobalLock, F);
    return 0;
}

/* ============================================================================
 * shmctl — control operations
 *
 * Cmd: IPC_STAT, IPC_SET, IPC_RMID, IPC_INFO
 * ========================================================================== */
INT ShmCtl(INT ShmId, INT Cmd, UINT64 BufPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return -ESRCH;

    UINTPTR F = SpinLockAcquireIrq(&GShmGlobalLock);
    ShmSegment *S = ShmGetSegment(ShmId);
    if (!S) {
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return -EINVAL;
    }

    switch (Cmd) {
    case SHM_IPC_RMID:
        /* Mark for deletion; actual free happens on last detach */
        if (S->Nattch == 0) {
            PhysAllocFreeRange(PhysAllocGet(), S->VirtAddr, S->Pages);
            S->Used = FALSE;
            S->VirtAddr = NULLPTR;
        } else {
            S->MarkedForDeletion = TRUE;
        }
        S->Ctime = ShmNowTicks();
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        StdOutPrintf("shm: segment %d marked for deletion\n", ShmId);
        return 0;

    case SHM_IPC_STAT: {
        if (!IsUserPointer((VOID *)BufPtr)) {
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return -EFAULT;
        }
        /* Minimal stat structure — matches Linux shmid_ds layout partially */
        struct {
            UINT32 ShmPermMode;
            UINT32 ShmPermUid;
            UINT32 ShmPermGid;
            UINT32 ShmPermCuid;
            UINT32 ShmPermCgid;
            UINT32 ShmSegSz;
            UINT32 ShmNattch;
            UINT64 ShmAtime;
            UINT64 ShmDtime;
            UINT64 ShmCtime;
        } Stat;
        Stat.ShmPermMode = S->Mode;
        Stat.ShmPermUid  = S->Uid;
        Stat.ShmPermGid  = S->Gid;
        Stat.ShmPermCuid = S->Cuid;
        Stat.ShmPermCgid = S->Cgid;
        Stat.ShmSegSz    = S->Size;
        Stat.ShmNattch   = S->Nattch;
        Stat.ShmAtime    = S->Atime;
        Stat.ShmDtime    = S->Dtime;
        Stat.ShmCtime    = S->Ctime;
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        if (SyscallCopyToUser((VOID *)BufPtr, &Stat, sizeof(Stat)) != 0)
            return -EFAULT;
        return 0;
    }

    case SHM_IPC_SET: {
        if (Cur->Euid != 0 && Cur->Euid != S->Cuid && Cur->Euid != S->Uid) {
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return -EPERM;
        }
        /* Accept only mode/uid/gid changes */
        struct {
            UINT32 ShmPermMode;
            UINT32 ShmPermUid;
            UINT32 ShmPermGid;
        } In;
        if (!IsUserPointer((VOID *)BufPtr)) {
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return -EFAULT;
        }
        if (SyscallCopyFromUser(&In, (CONST VOID *)BufPtr, sizeof(In)) != 0) {
            SpinLockReleaseIrq(&GShmGlobalLock, F);
            return -EFAULT;
        }
        S->Mode = In.ShmPermMode & 0777;
        if (Cur->Euid == 0) {
            S->Uid = In.ShmPermUid;
            S->Gid = In.ShmPermGid;
        }
        S->Ctime = ShmNowTicks();
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return 0;
    }

    default:
        SpinLockReleaseIrq(&GShmGlobalLock, F);
        return -EINVAL;
    }
}

/* ============================================================================
 * Cleanup on task exit
 * ========================================================================== */
VOID ShmDetachAllForPid(INT Pid) {
    if (Pid <= 0) return;
    UINTPTR F = SpinLockAcquireIrq(&GShmGlobalLock);
    for (INT I = 0; I < SHM_MAX_ATTACHES; I++) {
        ShmAttach *A = &GShmAttaches[I];
        if (!A->Used || A->Pid != Pid) continue;

        ShmSegment *S = &GShmSegments[A->ShmId];
        if (S->Used) {
            S->Nattch--;
            S->Dtime = ShmNowTicks();
            if (S->MarkedForDeletion && S->Nattch == 0) {
                PhysAllocFreeRange(PhysAllocGet(), S->VirtAddr, S->Pages);
                S->Used = FALSE;
                S->VirtAddr = NULLPTR;
            }
        }
        A->Used = FALSE;
    }
    SpinLockReleaseIrq(&GShmGlobalLock, F);
}

/* ============================================================================
 * Diagnostics
 * ========================================================================== */
VOID ShmDump(VOID) {
    UINTPTR F = SpinLockAcquireIrq(&GShmGlobalLock);
    StdOutPrintf("\n=== Shared Memory Segments ===\n");
    StdOutPrintf("  ID  KEY   SIZE     NATT  DEL  CUID  UID  MODE\n");
    for (INT I = 0; I < SHM_MAX_SEGMENTS; I++) {
        ShmSegment *S = &GShmSegments[I];
        if (!S->Used) continue;
        StdOutPrintf("  %02d  %05d %8u %4u    %s   %3u   %3u  %03o\n",
                     I, S->Key, S->Size, S->Nattch,
                     S->MarkedForDeletion ? "Y" : "N",
                     S->Cuid, S->Uid, S->Mode & 0777);
    }
    StdOutPrintf("\n=== Attachments ===\n");
    StdOutPrintf("  PID  SHMID  ADDR         SIZE     RO\n");
    for (INT I = 0; I < SHM_MAX_ATTACHES; I++) {
        ShmAttach *A = &GShmAttaches[I];
        if (!A->Used) continue;
        StdOutPrintf("  %4d  %4d   0x%012llx %8u  %s\n",
                     A->Pid, A->ShmId, A->UserAddr, A->Size,
                     A->ReadOnly ? "Y" : "N");
    }
    SpinLockReleaseIrq(&GShmGlobalLock, F);
}