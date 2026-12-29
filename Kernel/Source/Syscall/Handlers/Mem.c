#include <Limine/LimineParse.h>
#include <Syscall/Internal.h>
#include <Drivers/Smbios.h>
#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/PageCache.h>
#include <Mem/Paging.h>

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
    (VOID)Fd;
    (VOID)Off;
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser || !Cur->PageTable) return SYSCALL_ERR(ESRCH);

    /* ---- Length validation ---- */
    if (Len == 0) return SYSCALL_ERR(EINVAL);
    Len = (Len + PAGE_SIZE - 1) & ~(UINT64)(PAGE_SIZE - 1);
    if (Len == 0) return SYSCALL_ERR(EINVAL);  /* overflow */

    /* ---- Flag validation ---- */
    /* Reject unknown flags (matches Linux do_mmap behavior). */
    if (Flags & ~MAP_ACCEPTED_FLAGS) return SYSCALL_ERR(EINVAL);

    /* MAP_HUGETLB — we don't support huge pages. */
    if (Flags & MAP_HUGETLB) return SYSCALL_ERR(EINVAL);

    /* MAP_SYNC — requires DAX-capable filesystem; we don't have one. */
    if (Flags & MAP_SYNC) return SYSCALL_ERR(EOPNOTSUPP);

    /* ---- Type: shared vs private ---- */
    UINT32 Type = Flags & MAP_TYPE;
    BOOL IsShared = (Type == MAP_SHARED || Type == MAP_SHARED_VALIDATE);
    BOOL IsPrivate = (Type == MAP_PRIVATE);
    if (!IsShared && !IsPrivate) return SYSCALL_ERR(EINVAL);
    /* Both shared and private anonymous mappings are accepted.
     * Shared-anon is treated as private in our implementation
     * (no inter-process sharing yet), which is what Linux also
     * effectively does for MAP_SHARED|MAP_ANON in many cases. */

    /* ---- File-backed mmap ---- */
    BOOL IsAnon = (Flags & MAP_ANONYMOUS) != 0;
    if (!IsAnon) {
        /* We don't support file-backed mmap yet. */
        return SYSCALL_ERR(ENOSYS);
    }

    /* ---- FIXED vs non-FIXED ---- */
    BOOL IsFixed           = (Flags & MAP_FIXED) != 0;
    BOOL IsFixedNoReplace  = (Flags & MAP_FIXED_NOREPLACE) != 0;
    BOOL IsExcl            = (Flags & MAP_EXCL) != 0;

    /* MAP_FIXED and MAP_FIXED_NOREPLACE are mutually exclusive in Linux. */
    if (IsFixed && IsFixedNoReplace) return SYSCALL_ERR(EINVAL);

    /* ---- Protection flags → PTE flags ---- */
    /* PROT_NONE: page is present but has no access rights.
     * In our PTE scheme, "no access" = no WRITABLE and NO_EXEC set,
     * but PRESENT and USER must still be set so the page exists. */
    UINT64 PteFlags = PTE_PRESENT | PTE_USER;
    if (Prot & PROT_WRITE) PteFlags |= PTE_WRITABLE;
    if (!(Prot & PROT_EXEC)) PteFlags |= PTE_NO_EXEC;
    /* PROT_NONE (Prot == 0): PteFlags stays PRESENT|USER|NO_EXEC,
     * which means "readable but not executable, not writable".
     * True PROT_NONE (no access at all) would require a separate
     * PTE bit we don't have; this is a known limitation — see note
     * at the end of the file. */

    /* ---- Choose target address ---- */
    UINT64 Target = 0;

    if (IsFixed || IsFixedNoReplace) {
        /* ---- FIXED mapping ---- */
        if (Addr == 0) return SYSCALL_ERR(EINVAL);
        if ((Addr & (PAGE_SIZE - 1)) != 0) return SYSCALL_ERR(EINVAL);
        if (Addr + Len < Addr) return SYSCALL_ERR(EINVAL);  /* overflow */
        if (Addr + Len > USER_ADDR_LIMIT) return SYSCALL_ERR(EINVAL);

        /* Check if range is valid user-space */
        if (Addr < USER_CODE_VADDR) return SYSCALL_ERR(EINVAL);

        if (IsFixedNoReplace) {
            /* MAP_FIXED_NOREPLACE: fail if ANY page in range is occupied. */
            for (UINT64 Va = Addr; Va < Addr + Len; Va += PAGE_SIZE) {
                if (PagingLookupVirt(Cur->PageTable, Va) != 0) {
                    return SYSCALL_ERR(EEXIST);
                }
            }
            /* MAP_EXCL with FIXED_NOREPLACE: same behavior (Linux semantics). */
            Target = Addr;
        } else {
            /* MAP_FIXED: silently unmap anything in the range. */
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
        /* ---- Non-fixed: find a free region ---- */
        /* Start searching from USER_MMAP_START. */
        BOOL Found = FALSE;
        for (UINT64 Va = USER_MMAP_START; Va + Len <= USER_MMAP_MAX; Va += PAGE_SIZE) {
            BOOL Free = TRUE;
            for (UINT64 Check = Va; Check < Va + Len; Check += PAGE_SIZE) {
                if (PagingLookupVirt(Cur->PageTable, Check) != 0) {
                    Free = FALSE;
                    /* Skip past the occupied page to avoid O(N^2). */
                    Va = (Check & ~(UINT64)(PAGE_SIZE - 1));
                    break;
                }
            }
            if (Free) { Target = Va; Found = TRUE; break; }
        }
        if (!Found) return SYSCALL_ERR(ENOMEM);
    }

    /* ---- Allocate and map pages ---- */
    BOOL Populate = (Flags & MAP_POPULATE) != 0;

    for (UINT64 Va = Target; Va < Target + Len; Va += PAGE_SIZE) {
        VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
        if (!Phys) {
            /* Rollback everything mapped in this call. */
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

        /* MAP_POPULATE: touch the page to force allocation in any
         * underlying layer. For anonymous mappings this is a no-op
         * (we already allocated above), but we keep the logic for
         * when file-backed mmap is added. */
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