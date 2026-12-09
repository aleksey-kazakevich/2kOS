#include <Syscall/Internal.h>
#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>

/* ============================================================================
 * brk / mmap / munmap
 * ========================================================================== */

UINT64 SysBrkHandler(UINT64 NewBrk) {
    Task *Current = GetCurrentTask();
    if (!Current || !Current->IsUser) return SYSCALL_ERR(ESRCH);

    UINT64 OldBrk = Current->BrkCurrent;

    if (NewBrk == 0) return OldBrk;
    if (NewBrk < Current->BrkStart) return OldBrk;
    if (NewBrk > Current->BrkMax)   return OldBrk;

    UINT64 OldPage = (OldBrk  + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    UINT64 NewPage = (NewBrk + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);

    if (NewPage > OldPage) {
        UINT64 Flags = PTE_PRESENT | PTE_WRITABLE | PTE_USER | PTE_NO_EXEC;

        UINT64 FirstMapped = 0;
        BOOL   AnyMapped   = FALSE;

        for (UINT64 Va = OldPage; Va < NewPage; Va += PAGE_SIZE) {
            if (PagingLookupVirt(Current->PageTable, Va) != 0) continue;

            VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
            if (!Phys) {
                if (AnyMapped) {
                    for (UINT64 R = FirstMapped; R < Va; R += PAGE_SIZE) {
                        UINT64 RP = PagingLookupVirt(Current->PageTable, R);
                        if (RP) {
                            PagingUnmapPage(Current->PageTable, R);
                            PhysAllocFreePage(PhysAllocGet(),
                                (VOID *)(RP & ~(UINT64)(PAGE_SIZE - 1)));
                        }
                    }
                }
                return OldBrk;
            }

            MemSet((VOID *)PhysToVirt((UINT64)Phys), 0, PAGE_SIZE);

            if (PagingMapPage(Current->PageTable, Va, (UINT64)Phys, Flags) != SUCCESS) {
                PhysAllocFreePage(PhysAllocGet(), Phys);
                if (AnyMapped) {
                    for (UINT64 R = FirstMapped; R < Va; R += PAGE_SIZE) {
                        UINT64 RP = PagingLookupVirt(Current->PageTable, R);
                        if (RP) {
                            PagingUnmapPage(Current->PageTable, R);
                            PhysAllocFreePage(PhysAllocGet(),
                                (VOID *)(RP & ~(UINT64)(PAGE_SIZE - 1)));
                        }
                    }
                }
                return OldBrk;
            }

            if (!AnyMapped) { FirstMapped = Va; AnyMapped = TRUE; }
        }
    } else if (NewPage < OldPage) {
        for (UINT64 Va = NewPage; Va < OldPage; Va += PAGE_SIZE) {
            UINT64 Phys = PagingLookupVirt(Current->PageTable, Va);
            if (Phys) {
                PagingUnmapPage(Current->PageTable, Va);
                PhysAllocFreePage(PhysAllocGet(),
                                  (VOID *)(Phys & ~(UINT64)(PAGE_SIZE - 1)));
            }
        }
    }

    Current->BrkCurrent = NewBrk;
    return NewBrk;
}

UINT64 SysMmapHandler(UINT64 Addr, UINT64 Len, UINT64 Prot,
                      UINT64 Flags, UINT64 Fd, UINT64 Off) {
    (VOID)Fd;
    (VOID)Off;

    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser || !Cur->PageTable) return SYSCALL_ERR(ESRCH);

    if (Len == 0) return SYSCALL_ERR(EINVAL);

    Len = (Len + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    if (Len == 0) return SYSCALL_ERR(EINVAL);

    BOOL IsFixed = (Flags & MAP_FIXED) != 0;
    BOOL IsAnon  = (Flags & MAP_ANONYMOUS) != 0;
    if (!IsAnon) return SYSCALL_ERR(ENOSYS);

    UINT64 PteFlags = PTE_PRESENT | PTE_USER;
    if (Prot & PROT_WRITE) PteFlags |= PTE_WRITABLE;
    if (!(Prot & PROT_EXEC)) PteFlags |= PTE_NO_EXEC;

    UINT64 Target = Addr;

    if (!IsFixed) {
        Target = USER_MMAP_START;

        for (UINT64 Va = USER_MMAP_START; Va + Len <= USER_MMAP_MAX; Va += PAGE_SIZE) {
            BOOL Free = TRUE;
            for (UINT64 Check = Va; Check < Va + Len; Check += PAGE_SIZE) {
                if (PagingLookupVirt(Cur->PageTable, Check) != 0) {
                    Free = FALSE;
                    break;
                }
            }
            if (Free) { Target = Va; break; }
            Target = 0;
        }
        if (Target == 0) return SYSCALL_ERR(ENOMEM);
    } else {
        if (Addr == 0) return SYSCALL_ERR(EINVAL);
        if ((Addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_ERR(EINVAL);
        if (Addr + Len < Addr) return SYSCALL_ERR(EINVAL);

        for (UINT64 Va = Addr; Va < Addr + Len; Va += PAGE_SIZE) {
            UINT64 Phys = PagingLookupVirt(Cur->PageTable, Va);
            if (Phys) {
                PagingUnmapPage(Cur->PageTable, Va);
                PhysAllocFreePage(PhysAllocGet(),
                                  (VOID *)(Phys & ~(UINT64)(PAGE_SIZE - 1)));
            }
        }
    }

    for (UINT64 Va = Target; Va < Target + Len; Va += PAGE_SIZE) {
        VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
        if (!Phys) {
            for (UINT64 Back = Target; Back < Va; Back += PAGE_SIZE) {
                UINT64 P = PagingLookupVirt(Cur->PageTable, Back);
                if (P) {
                    PagingUnmapPage(Cur->PageTable, Back);
                    PhysAllocFreePage(PhysAllocGet(),
                                      (VOID *)(P & ~(UINT64)(PAGE_SIZE - 1)));
                }
            }
            return SYSCALL_ERR(ENOMEM);
        }
        MemSet((VOID *)PhysToVirt((UINT64)Phys), 0, PAGE_SIZE);
        if (PagingMapPage(Cur->PageTable, Va, (UINT64)Phys, PteFlags) != SUCCESS) {
            PhysAllocFreePage(PhysAllocGet(), Phys);
            for (UINT64 Back = Target; Back < Va; Back += PAGE_SIZE) {
                UINT64 P = PagingLookupVirt(Cur->PageTable, Back);
                if (P) {
                    PagingUnmapPage(Cur->PageTable, Back);
                    PhysAllocFreePage(PhysAllocGet(),
                                      (VOID *)(P & ~(UINT64)(PAGE_SIZE - 1)));
                }
            }
            return SYSCALL_ERR(ENOMEM);
        }
    }

    return Target;
}

UINT64 SysMunmapHandler(UINT64 Addr, UINT64 Len) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser || !Cur->PageTable) return SYSCALL_ERR(ESRCH);

    if (Len == 0) return SYSCALL_ERR(EINVAL);
    if ((Addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_ERR(EINVAL);

    Len = (Len + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    if (Len == 0) return SYSCALL_ERR(EINVAL);
    if (Addr + Len < Addr) return SYSCALL_ERR(EINVAL);

    if (Addr < USER_CODE_VADDR) return SYSCALL_ERR(EINVAL);
    if (Addr + Len > USER_STACK_TOP - USER_STACK_DEFAULT) return SYSCALL_ERR(EINVAL);

    for (UINT64 Va = Addr; Va < Addr + Len; Va += PAGE_SIZE) {
        UINT64 Phys = PagingLookupVirt(Cur->PageTable, Va);
        if (Phys) {
            PagingUnmapPage(Cur->PageTable, Va);
            PhysAllocFreePage(PhysAllocGet(),
                              (VOID *)(Phys & ~(UINT64)(PAGE_SIZE - 1)));
        }
    }
    return 0;
}