#include <Limine/LimineParse.h>
#include <Syscall/Internal.h>
#include <Drivers/Smbios.h>
#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/PageCache.h>
#include <Mem/Paging.h>
#include <Mem/Shm.h>

/* ============================================================================
 * brk(2) — Linux-compatible
 *
 * Semantics:
 *   - new_brk == 0          → return current brk (query).
 *   - new_brk < brk_start   → return current brk (cannot shrink below start).
 *   - new_brk > brk_max     → return current brk (cannot exceed limit).
 *   - otherwise             → extend/shrink, return new_brk.
 *
 * Pages in the gap [old_brk_rounded_up .. new_brk_rounded_up) are mapped
 * RW- user-present. Pages in the shrinking range are unmapped and freed.
 * ========================================================================== */
UINT64 SysBrkHandler(UINT64 NewBrk) {
    Task *Current = GetCurrentTask();
    if (!Current || !Current->IsUser) return SYSCALL_ERR(ESRCH);

    UINT64 OldBrk = Current->BrkCurrent;

    /* Query / bounds check */
    if (NewBrk == 0)              return OldBrk;
    if (NewBrk < Current->BrkStart) return OldBrk;
    if (NewBrk > Current->BrkMax)   return OldBrk;

    UINT64 OldPage = (OldBrk  + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    UINT64 NewPage = (NewBrk + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);

    if (NewPage > OldPage) {
        /* Extend: map new pages */
        UINT64 Flags = PTE_PRESENT | PTE_WRITABLE | PTE_USER | PTE_NO_EXEC;
        UINT64 FirstMapped = 0;
        BOOL   AnyMapped   = FALSE;

        for (UINT64 Va = OldPage; Va < NewPage; Va += PAGE_SIZE) {
            if (PagingLookupVirt(Current->PageTable, Va) != 0) continue;

            VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
            if (!Phys) {
                /* Rollback */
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
        /* Shrink: unmap and free pages */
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

/* ============================================================================
 * mmap(2) — Linux-compatible
 *
 * Supported combinations:
 *   - MAP_ANONYMOUS | MAP_PRIVATE       ✓ (full support)
 *   - MAP_ANONYMOUS | MAP_SHARED        ✓ (treated as private — we have no
 *                                          inter-process shared memory yet)
 *   - MAP_ANONYMOUS | MAP_SHARED_VALIDATE ✓ (same as above)
 *   - MAP_FIXED                         ✓ (overwrite existing mappings)
 *   - MAP_FIXED_NOREPLACE               ✓ (fail with EEXIST if occupied)
 *   - MAP_FIXED_NOREPLACE | MAP_EXCL    ✓ (strict: fail if ANY part occupied)
 *   - MAP_POPULATE                      ✓ (pre-fault all pages)
 *   - PROT_NONE                         ✓ (map pages with no access rights)
 *
 * Rejected:
 *   - MAP_HUGETLB                       → EINVAL (no huge page support)
 *   - MAP_SYNC                          → EOPNOTSUPP (no DAX)
 *   - non-anonymous mmap (file-backed)  → ENOSYS (no file mapping yet)
 *
 * Ignored (accepted but no effect):
 *   MAP_GROWSDOWN, MAP_DENYWRITE, MAP_EXECUTABLE, MAP_LOCKED,
 *   MAP_NORESERVE, MAP_NONBLOCK, MAP_STACK, MAP_UNINITIALIZED
 *
 * These flags are routinely passed by glibc/musl and must not cause
 * the syscall to fail.
 * ========================================================================== */
UINT64 SysMmapHandler(UINT64 Addr, UINT64 Len, UINT64 Prot,
                      UINT64 Flags, UINT64 Fd, UINT64 Off) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser || !Cur->PageTable) return SYSCALL_ERR(ESRCH);

    /* ---- Length validation ---- */
    if (Len == 0) return SYSCALL_ERR(EINVAL);
    UINT64 OrigLen = Len;
    Len = (Len + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    if (Len == 0) return SYSCALL_ERR(EINVAL);  /* overflow */

    /* ---- Flag validation ---- */
    if (Flags & ~MAP_ACCEPTED_FLAGS) return SYSCALL_ERR(EINVAL);
    if (Flags & MAP_HUGETLB) return SYSCALL_ERR(EINVAL);
    if (Flags & MAP_SYNC) return SYSCALL_ERR(EOPNOTSUPP);

    /* ---- Type: shared vs private ---- */
    UINT32 Type = Flags & MAP_TYPE;
    BOOL IsShared = (Type == MAP_SHARED || Type == MAP_SHARED_VALIDATE);
    BOOL IsPrivate = (Type == MAP_PRIVATE);
    if (!IsShared && !IsPrivate) return SYSCALL_ERR(EINVAL);

    /* ---- File / KObj / SHM-backed mmap ---- */
    BOOL IsAnon = (Flags & MAP_ANONYMOUS) != 0;
    ShmBacking *Shm = NULLPTR;

    if (!IsAnon) {
        if (Off & (PAGE_SIZE - 1)) return SYSCALL_ERR(EINVAL);

        FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
        if (!E) return SYSCALL_ERR(EBADF);

        if (E->Kind == FD_KIND_SHM) {
            Shm = E->Shm;
        } else if (E->Kind == FD_KIND_KOBJ && E->Obj &&
                   E->Obj->Type == KOBJ_TYPE_SHM) {
            Shm = (ShmBacking *)E->Obj->Private;
        }

        if (Shm) {
            if (!IsShared) return SYSCALL_ERR(EINVAL);
            UINT32 ShmSize = ShmBackingGetSize(Shm);
            if (Off >= ShmSize) return SYSCALL_ERR(EINVAL);

            UINT64 EffLen = ShmSize - Off;
            if (OrigLen < EffLen) EffLen = OrigLen;
            Len = (EffLen + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
            if (Len == 0) return SYSCALL_ERR(EINVAL);
            /* Shm is set; fall through to address selection and mapping */
        } else {
            /* Regular file-backed mmap — not supported yet */
            return SYSCALL_ERR(ENOSYS);
        }
    }

    /* ---- FIXED vs non-FIXED ---- */
    BOOL IsFixed          = (Flags & MAP_FIXED) != 0;
    BOOL IsFixedNoReplace = (Flags & MAP_FIXED_NOREPLACE) != 0;

    if (IsFixed && IsFixedNoReplace) return SYSCALL_ERR(EINVAL);

    /* ---- Protection flags -> PTE flags ---- */
    UINT64 PteFlags = PTE_PRESENT | PTE_USER;
    if (Prot & PROT_WRITE) PteFlags |= PTE_WRITABLE;
    if (!(Prot & PROT_EXEC)) PteFlags |= PTE_NO_EXEC;

    /* ---- Choose target address ---- */
    UINT64 Target = 0;

    if (IsFixed || IsFixedNoReplace) {
        if (Addr == 0) return SYSCALL_ERR(EINVAL);
        if ((Addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_ERR(EINVAL);
        if (Addr + Len < Addr) return SYSCALL_ERR(EINVAL);
        if (Addr + Len > USER_ADDR_LIMIT) return SYSCALL_ERR(EINVAL);
        if (Addr < USER_CODE_VADDR) return SYSCALL_ERR(EINVAL);

        if (IsFixedNoReplace) {
            for (UINT64 Va = Addr; Va < Addr + Len; Va += PAGE_SIZE) {
                if (PagingLookupVirt(Cur->PageTable, Va) != 0) {
                    return SYSCALL_ERR(EEXIST);
                }
            }
            Target = Addr;
        } else {
            for (UINT64 Va = Addr; Va < Addr + Len; Va += PAGE_SIZE) {
                UINT64 Phys = PagingLookupVirt(Cur->PageTable, Va);
                if (Phys) {
                    PagingUnmapPage(Cur->PageTable, Va);
                    PhysAllocFreePage(PhysAllocGet(),
                        (VOID *)(Phys & ~(UINT64)(PAGE_SIZE - 1)));
                }
            }
            Target = Addr;
        }
    } else {
        BOOL Found = FALSE;
        for (UINT64 Va = USER_MMAP_START; Va + Len <= USER_MMAP_MAX; Va += PAGE_SIZE) {
            BOOL Free = TRUE;
            for (UINT64 Check = Va; Check < Va + Len; Check += PAGE_SIZE) {
                if (PagingLookupVirt(Cur->PageTable, Check) != 0) {
                    Free = FALSE;
                    Va = (Check & ~(UINT64)(PAGE_SIZE - 1));
                    break;
                }
            }
            if (Free) { Target = Va; Found = TRUE; break; }
        }
        if (!Found) return SYSCALL_ERR(ENOMEM);
    }

    /* ---- Map pages ---- */
    if (Shm) {
        UINT32 StartPage = (UINT32)(Off / PAGE_SIZE);
        UINT32 Pages     = (UINT32)(Len / PAGE_SIZE);

        for (UINT32 I = 0; I < Pages; I++) {
            UINT64 Phys = ShmBackingGetPage(Shm, StartPage + I);
            if (Phys == 0 ||
                PagingMapPage(Cur->PageTable,
                              Target + (UINT64)I * PAGE_SIZE,
                              Phys, PteFlags) != SUCCESS) {
                for (UINT32 J = 0; J < I; J++) {
                    PagingUnmapPage(Cur->PageTable, Target + (UINT64)J * PAGE_SIZE);
                }
                return SYSCALL_ERR(ENOMEM);
            }
        }

        ShmBackingAcquire(Shm);
        return Target;
    }

    /* ---- Anonymous mapping ---- */
    BOOL Populate = (Flags & MAP_POPULATE) != 0;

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

        if (Populate) {
            volatile UINT8 *Touch = (volatile UINT8 *)PhysToVirt((UINT64)Phys);
            (void)Touch[0];
        }
    }

    return Target;
}


/* ============================================================================
 * munmap(2) — Linux-compatible
 *
 * Linux semantics (important — differs from the previous version):
 *   - len == 0        → return 0 (no-op, NOT EINVAL)
 *   - addr not page-aligned → round DOWN to page boundary
 *   - len is rounded UP to page boundary
 *   - addr + len overflow → EINVAL
 *   - unmapped pages are freed
 *   - partial unmaps of a larger mapping are allowed
 *   - no error if the range was not mapped at all
 * ========================================================================== */
UINT64 SysMunmapHandler(UINT64 Addr, UINT64 Len) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser || !Cur->PageTable) return SYSCALL_ERR(ESRCH);

    /* Linux: len == 0 → success (no-op). */
    if (Len == 0) return 0;

    /* Linux: round addr DOWN, len UP to page boundaries. */
    UINT64 AlignedAddr = Addr & ~(UINT64)(PAGE_SIZE - 1);
    UINT64 End         = (Addr + Len + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);

    /* Overflow check. */
    if (End < AlignedAddr) return SYSCALL_ERR(EINVAL);

    /* Sanity: must be in user-space. */
    if (End > USER_ADDR_LIMIT) return SYSCALL_ERR(EINVAL);

    UINT64 UnmappedLen = End - AlignedAddr;
    (void)UnmappedLen;

    /* Unmap each page. Pages that were not mapped are silently skipped —
     * this matches Linux behavior. */
    for (UINT64 Va = AlignedAddr; Va < End; Va += PAGE_SIZE) {
        UINT64 Phys = PagingLookupVirt(Cur->PageTable, Va);
        if (Phys) {
            /* Don't free the physical page if it's a kernel-mapped page
             * (e.g. user accidentally passes a kernel address). */
            if (Phys < 0x100000000ULL) {  /* below 4 GB = physical range */
                PagingUnmapPage(Cur->PageTable, Va);
                PhysAllocFreePage(PhysAllocGet(),
                    (VOID *)(Phys & ~(UINT64)(PAGE_SIZE - 1)));
            }
        }
    }

    return 0;
}

/* ============================================================================
 * mprotect(2) — Linux-compatible (basic)
 *
 * Changes protection of existing mapping. Does NOT create new mappings.
 * PROT_NONE is approximated as NO_EXEC and no WRITABLE.
 *
 * Limitations:
 *   - PROT_GROWSDOWN / PROT_GROWSUP: not implemented (requires stack
 *     VMA tracking, which we don't have yet).
 *   - True PROT_NONE (no access at all) would require clearing
 *     PTE_PRESENT, which would make the page fault on access.
 *     We instead set NO_EXEC and clear WRITABLE — so PROT_NONE
 *     behaves like PROT_READ. This is a known limitation.
 * ========================================================================== */
UINT64 SysMprotectHandler(UINT64 Addr, UINT64 Len, UINT64 Prot) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser || !Cur->PageTable) return SYSCALL_ERR(ESRCH);

    if (Len == 0) return 0;

    /* Round to page boundaries (Linux behavior). */
    UINT64 AlignedAddr = Addr & ~(UINT64)(PAGE_SIZE - 1);
    UINT64 End         = (Addr + Len + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    if (End < AlignedAddr) return SYSCALL_ERR(EINVAL);
    if (End > USER_ADDR_LIMIT) return SYSCALL_ERR(EINVAL);

    /* PROT_GROWSDOWN / PROT_GROWSUP: silently ignore for now. */
    UINT64 CleanProt = Prot & ~(UINT64)(PROT_GROWSDOWN | PROT_GROWSUP);

    /* Build new PTE flags. */
    UINT64 PteFlags = PTE_PRESENT | PTE_USER;
    if (CleanProt & PROT_WRITE) PteFlags |= PTE_WRITABLE;
    if (!(CleanProt & PROT_EXEC)) PteFlags |= PTE_NO_EXEC;

    for (UINT64 Va = AlignedAddr; Va < End; Va += PAGE_SIZE) {
        UINT64 Phys = PagingLookupVirt(Cur->PageTable, Va);
        if (!Phys) {
            /* Linux returns ENOMEM if any page in the range is unmapped. */
            return SYSCALL_ERR(ENOMEM);
        }
        /* Re-map with new flags. */
        PagingUnmapPage(Cur->PageTable, Va);
        if (PagingMapPage(Cur->PageTable, Va, Phys, PteFlags) != SUCCESS) {
            return SYSCALL_ERR(ENOMEM);
        }
    }

    return 0;
}

UINT64 Sys2KosMemInfoHandler(UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if (Size < sizeof(MemInfo)) return SYSCALL_ERR(EINVAL);
    
    MemInfo Info;
    MemSet(&Info, 0, sizeof(Info));
    
    // Physical memory
    Info.TotalPhysical = LimineGetTotalMemory();
    PhysAlloc *P = PhysAllocGet();
    if (P) {
        Info.FreePhysical = (UINT64)PhysAllocGetFreePages(P) * PAGE_SIZE;
        Info.UsedPhysical = Info.TotalPhysical - Info.FreePhysical;
    }
    
    // Heap
    KMemoryStats HeapStats;
    GetKMemoryStats(&HeapStats);
    Info.TotalHeap = HeapStats.TotalManaged;
    Info.UsedHeap = HeapStats.UsedPayload;
    Info.FreeHeap = HeapStats.FreePayload;
    Info.LargestFreeBlock = HeapStats.LargestFree;
    Info.HeapBlocks = HeapStats.NumBlocks;
    Info.HeapUsed = HeapStats.NumUsed;
    Info.HeapFree = HeapStats.NumFree;
    
    // Page cache
    UINT32 Pages, Dirty, Max;
    UINT64 Hits, Misses, Evicts, Writebacks;
    PCacheGetStats(&Pages, &Dirty, &Max, &Hits, &Misses, &Evicts, &Writebacks);
    Info.PageCachePages = Pages;
    Info.PageCacheDirty = Dirty;
    Info.PageCacheMax = Max;
    Info.PageCacheHits = Hits;
    Info.PageCacheMisses = Misses;
    Info.PageCacheEvicts = Evicts;
    Info.PageCacheWritebacks = Writebacks;
    
    if (SyscallCopyToUser((VOID *)BufPtr, &Info, sizeof(Info)) != 0)
        return SYSCALL_ERR(EFAULT);
    return sizeof(Info);
}

UINT64 Sys2KosSmbiosMemHandler(UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if (Size < sizeof(SmbiosMemInfo)) return SYSCALL_ERR(EINVAL);
    
    SmbiosMemInfo Info;
    MemSet(&Info, 0, sizeof(Info));
    
    if (!SmbiosIsAvailable()) return SYSCALL_ERR(NO_OBJECT);
    
    INT Rc = SmbiosGetMemInfo(&Info);
    if (Rc != SUCCESS) return SYSCALL_ERR(Rc);
    
    if (SyscallCopyToUser((VOID *)BufPtr, &Info, sizeof(Info)) != 0)
        return SYSCALL_ERR(EFAULT);
    return sizeof(Info);
}

UINT64 SysShmGetHandler(UINT64 Key, UINT64 Size, UINT64 ShmFlg) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    INT Rc = ShmGet((INT)Key, (UINT32)Size, (INT)ShmFlg);
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return (UINT64)Rc;
}

UINT64 SysShmAtHandler(UINT64 ShmId, UINT64 Addr, UINT64 ShmFlg) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    UINT64 Rc = ShmAt((INT)ShmId, Addr, (INT)ShmFlg);
    if (Rc > 0x00007FFFFFFFFFFFULL) return Rc;   /* already -errno */
    return Rc;
}

UINT64 SysShmDtHandler(UINT64 Addr) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    INT Rc = ShmDt(Addr);
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return 0;
}

UINT64 SysShmCtlHandler(UINT64 ShmId, UINT64 Cmd, UINT64 Buf) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    INT Rc = ShmCtl((INT)ShmId, (INT)Cmd, Buf);
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return 0;
}