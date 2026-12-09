#include <Mem/PhysAlloc.h>
#include <CpuFeatures.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Io/StdErr.h>
#include <SpinLock.h>
#include <Asm/Cpu.h>
#include <Basecon.h>
#include <Return.h>
#include <Smp.h>

// ============================================================================
// Global state
// ============================================================================

STATIC PagingState GPagingState = {
    .Level       = PAGING_LEVEL_4,
    .RootTable   = NULLPTR,
    .Initialized = FALSE
};

STATIC SpinLock GPagingLock;

// ============================================================================
// Internal helpers
// ============================================================================

STATIC UINT64 *AllocTablePage(UINT64 *PhysOut) {
    VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
    if (!Phys) return NULLPTR;

    UINT64 PhysAddr = (UINT64)Phys & PAGE_MASK;
    UINT64 *Virt = (UINT64 *)PhysToVirt(PhysAddr);
    MemSet(Virt, 0, PAGE_SIZE);

    if (PhysOut) *PhysOut = PhysAddr;
    return Virt;
}

// Propagate the USER bit down through every existing intermediate table
// so that the CPU allows user-mode access to the leaf.
STATIC VOID MarkUserPath(UINT64 *Table, UINT64 EntryIndex) {
    if (Table[EntryIndex] & PTE_PRESENT) {
        Table[EntryIndex] |= PTE_USER;
    }
}

// Returns the next-level table, allocating it if needed and if Allocate.
//
// On huge-page split:
//   - the intermediate table entry is rewritten as a table pointer,
//   - every 4K leaf is filled with the original huge page's flags,
//   - the original huge mapping's TLB entries are invalidated across
//     the whole huge range (see SplitHugePage for details).
//
// The function does NOT modify TLB; the caller (PagingMapPageLocked) is
// responsible for invalidation because it knows the final virtual address.
STATIC UINT64* GetNextLevel(UINT64 *Table, UINT64 Index, UINT64 WalkFlags,
                            BOOL Allocate, BOOL *OutWasSplit) {
    if (OutWasSplit) *OutWasSplit = FALSE;

    UINT64 Entry = Table[Index];

    if (Entry & PTE_HUGE) {
        if (!Allocate) return NULLPTR;

        UINT64 HugePhys = Entry & HUGE_PAGE_MASK;

        // Preserve all meaningful leaf flags; drop bits that are part of
        // the huge physical address (12..20 for 2MB, 12..29 for 1GB).
        UINT64 LeafFlags = PTE_PRESENT;
        LeafFlags |= (Entry & (PTE_WRITABLE | PTE_USER | PTE_WRITE_THROUGH |
                               PTE_CACHE_DISABLE | PTE_GLOBAL |
                               PTE_NO_EXEC | PTE_DIRTY | PTE_ACCESSED));

        UINT64 PtPhys = 0;
        UINT64 *Pt = AllocTablePage(&PtPhys);
        if (!Pt) return NULLPTR;

        for (UINT64 I = 0; I < 512; I++) {
            Pt[I] = (HugePhys + I * PAGE_SIZE) | LeafFlags;
        }

        // Intermediate entry becomes a pointer to the fresh PT.
        Table[Index] = (PtPhys & PAGE_MASK) |
                       (WalkFlags & ~PTE_HUGE);

        if (OutWasSplit) *OutWasSplit = TRUE;
        return Pt;
    }

    if (!(Entry & PTE_PRESENT)) {
        if (!Allocate) return NULLPTR;

        UINT64 Phys = 0;
        UINT64 *Virt = AllocTablePage(&Phys);
        if (!Virt) return NULLPTR;

        Table[Index] = (Phys & PAGE_MASK) | WalkFlags;
        return Virt;
    }

    // Table already exists. If the caller wants USER access, OR it in.
    if ((WalkFlags & PTE_USER) && !(Entry & PTE_USER)) {
        Table[Index] = Entry | PTE_USER;
    }

    return (UINT64*)PhysToVirtPtr((VOID*)(Entry & PAGE_MASK));
}

// Walk from the root to the PT for VirtAddr, allocating intermediates.
// Returns the PT pointer. *OutWasSplit is set if any huge page was split
// along the path (caller must flush the whole huge range).
STATIC UINT64* WalkToPtLocked(UINT64 *RootTable, UINT64 VirtAddr,
                              UINT64 WalkFlags, BOOL *OutWasSplit) {
    BOOL SplitAny = FALSE;
    BOOL SplitHere = FALSE;

    UINT64 *Table = RootTable;

    // Optional PML5 level.
    if (PagingIs5Level()) {
        Table = GetNextLevel(Table, PML5_INDEX_5(VirtAddr),
                             WalkFlags, TRUE, &SplitHere);
        if (!Table) return NULLPTR;
        SplitAny |= SplitHere;
    }

    Table = GetNextLevel(Table, PagingPml4Index(VirtAddr),
                         WalkFlags, TRUE, &SplitHere);
    if (!Table) return NULLPTR;
    SplitAny |= SplitHere;

    Table = GetNextLevel(Table, PDPT_INDEX_4(VirtAddr),
                         WalkFlags, TRUE, &SplitHere);
    if (!Table) return NULLPTR;
    SplitAny |= SplitHere;

    Table = GetNextLevel(Table, PD_INDEX_4(VirtAddr),
                         WalkFlags, TRUE, &SplitHere);
    if (!Table) return NULLPTR;
    SplitAny |= SplitHere;

    if (OutWasSplit) *OutWasSplit = SplitAny;
    return Table;
}

// Lookup PT entries in a way that works on either level count and returns
// the whole chain for diagnostics / invalidation.
typedef struct {
    UINT64 *Pml5;      // NULL in 4-level mode
    UINT64 *Pml4;
    UINT64 *Pdpt;
    UINT64 *Pd;
    UINT64 *Pt;
    UINT64  Entry;
} PageWalk;

STATIC BOOL WalkExisting(UINT64 *RootTable, UINT64 VirtAddr, PageWalk *Out) {
    if (!RootTable || !Out) return FALSE;
    MemSet(Out, 0, sizeof(*Out));

    UINT64 *Table = RootTable;

    if (PagingIs5Level()) {
        Out->Pml5 = Table;
        UINT64 E = Table[PML5_INDEX_5(VirtAddr)];
        if (!(E & PTE_PRESENT)) return FALSE;
        Table = (UINT64*)PhysToVirtPtr((VOID*)(E & PAGE_MASK));
    }

    Out->Pml4 = Table;
    UINT64 E4 = Table[PagingPml4Index(VirtAddr)];
    if (!(E4 & PTE_PRESENT)) return FALSE;
    Table = (UINT64*)PhysToVirtPtr((VOID*)(E4 & PAGE_MASK));

    Out->Pdpt = Table;
    UINT64 E3 = Table[PDPT_INDEX_4(VirtAddr)];
    if (!(E3 & PTE_PRESENT)) return FALSE;
    if (E3 & PTE_HUGE) {                 // 1GB page
        Out->Entry = E3;
        return TRUE;
    }
    Table = (UINT64*)PhysToVirtPtr((VOID*)(E3 & PAGE_MASK));

    Out->Pd = Table;
    UINT64 E2 = Table[PD_INDEX_4(VirtAddr)];
    if (!(E2 & PTE_PRESENT)) return FALSE;
    if (E2 & PTE_HUGE) {                 // 2MB page
        Out->Entry = E2;
        return TRUE;
    }
    Table = (UINT64*)PhysToVirtPtr((VOID*)(E2 & PAGE_MASK));

    Out->Pt = Table;
    UINT64 E1 = Table[PT_INDEX_4(VirtAddr)];
    if (!(E1 & PTE_PRESENT)) return FALSE;
    Out->Entry = E1;
    return TRUE;
}

// ============================================================================
// Initialization
// ============================================================================

VOID PagingInit(VOID) {
    if (GPagingState.Initialized) return;

    SpinLockInit(&GPagingLock);

    // ---- Read current CR3 / CR4 ----
    UINT64 CR3;
    __asm__ VOLATILE("mov %%cr3, %0" : "=r"(CR3));
    UINT64 *CurrentRoot = (UINT64*)PhysToVirtPtr((VOID*)(CR3 & PAGE_MASK));

    UINT64 Cr4   = ReadCr4();
    BOOL   La57  = (Cr4 & (1ULL << 12)) != 0;   // CR4.LA57

    // ---- What does Limine say? ----
    UINT64 LimineMode = LimineGetPagingMode();   // 0=4lvl, 1=5lvl, ~0=not answered

    // ---- What does the CPU advertise? ----
    UINT32 Eax, Ebx, Ecx, Edx;
    Cpuid(0, &Eax, &Ebx, &Ecx, &Edx);
    UINT32 MaxLeaf = Eax;
    BOOL   CpuHasLa57 = FALSE;
    if (MaxLeaf >= 7) {
        Cpuid(7, &Eax, &Ebx, &Ecx, &Edx);
        CpuHasLa57 = (Ecx & (1U << 16)) != 0;
    }

    // ---- Determine active level ----
    // Trust CR4.LA57: it reflects the hardware state right now.
    // If Limine asked for 5-level but the CPU can't do it, CR4.LA57 will be 0
    // and we correctly stay in 4-level mode.
    GPagingState.Level     = La57 ? PAGING_LEVEL_5 : PAGING_LEVEL_4;
    GPagingState.RootTable = CurrentRoot;

    // ---- CPU features ----
    CpuEnableSmep();
    CpuEnableUmip();
    if (CpuHasAvx()) CpuEnableXsave();

    GPagingState.Initialized = TRUE;
}

// ============================================================================
// Getters / switch
// ============================================================================

UINT64 *PagingGetKernelRoot(VOID) { return GPagingState.RootTable; }
UINT8   PagingGetLevel(VOID)      { return GPagingState.Level; }

VOID PagingSwitch(UINT64 *RootTable) {
    if (!RootTable) RootTable = PagingGetKernelRoot();
    if (!RootTable) return;

    UINT64 WantPhys = VirtToPhys((UINT64)RootTable) & PAGE_MASK;
    UINT64 CurPhys  = ReadCr3() & PAGE_MASK;
    if (WantPhys == CurPhys) return;

    WriteCr3(WantPhys);
}

// ============================================================================
// Extended lookup
// ============================================================================

PagingLookupResult PagingLookupVirtEx(UINT64 *RootTable, UINT64 VirtAddr) {
    PagingLookupResult R;
    MemSet(&R, 0, sizeof(R));
    if (!RootTable) return R;

    PageWalk W;
    if (!WalkExisting(RootTable, VirtAddr, &W)) return R;

    UINT64 Entry = W.Entry;

    if (W.Pt) {
        R.Phys     = (Entry & PAGE_MASK) + (VirtAddr & (PAGE_SIZE - 1));
        R.Flags    = Entry & ~PAGE_MASK;
        R.PageSize = PAGE_SIZE;
        R.Present  = TRUE;
        return R;
    }

    if (W.Pd && (Entry & PTE_HUGE)) {
        R.Phys     = (Entry & HUGE_PAGE_MASK) + (VirtAddr & (PAGE_SIZE_2M - 1));
        R.Flags    = Entry & ~HUGE_PAGE_MASK;
        R.PageSize = PAGE_SIZE_2M;
        R.Present  = TRUE;
        return R;
    }

    if (W.Pdpt && (Entry & PTE_HUGE)) {
        R.Phys     = (Entry & HUGE_PAGE_MASK) + (VirtAddr & (PAGE_SIZE_1G - 1));
        R.Flags    = Entry & ~HUGE_PAGE_MASK;
        R.PageSize = PAGE_SIZE_1G;
        R.Present  = TRUE;
        return R;
    }

    return R;
}

UINT64 PagingLookupVirt(UINT64 *RootTable, UINT64 VirtAddr) {
    PagingLookupResult R = PagingLookupVirtEx(RootTable, VirtAddr);
    return R.Present ? R.Phys : 0;
}

VOID* PagingUserVirtToPtr(UINT64 *RootTable, UINT64 VirtAddr) {
    PagingLookupResult R = PagingLookupVirtEx(RootTable, VirtAddr);
    if (!R.Present) return NULLPTR;
    if (!(R.Flags & PTE_USER)) return NULLPTR;
    return (VOID*)PhysToVirt(R.Phys);
}

// ============================================================================
// Locked internals
// ============================================================================

STATIC INT PagingMapPageLocked(UINT64 *RootTable, UINT64 VirtAddr,
                                UINT64 PhysAddr, UINT64 Flags) {
    if (!RootTable) RETURN(NO_OBJECT);
    if (!IS_PAGE_ALIGNED(VirtAddr)) RETURN(INCORRECT_VALUE);
    if (!IS_PAGE_ALIGNED(PhysAddr)) RETURN(INCORRECT_VALUE);

    UINT64 WalkFlags = PTE_PRESENT | PTE_WRITABLE;
    if (Flags & PTE_USER) WalkFlags |= PTE_USER;

    BOOL WasSplit = FALSE;
    UINT64 *Pt = WalkToPtLocked(RootTable, VirtAddr, WalkFlags, &WasSplit);
    if (!Pt) RETURN(NO_MEMORY);

    UINT64 PteIndex = PT_INDEX_4(VirtAddr);
    Pt[PteIndex] = (PhysAddr & PAGE_MASK) | (Flags & ~PAGE_MASK) | PTE_PRESENT;

    // If a huge page was split along the way, the whole huge range
    // must be flushed from the TLB. Individual invlpg for the target
    // address is not enough because the TLB still holds the huge entry
    // for neighbouring 4K pages.
    if (WasSplit) {
        // Conservative flush: invalidate the whole 1GB window that
        // contains VirtAddr, page by page. Slow but correct; huge
        // pages are rare in this path.
        UINT64 Base = VirtAddr & ~(PAGE_SIZE_1G - 1);
        for (UINT64 Off = 0; Off < PAGE_SIZE_1G; Off += PAGE_SIZE) {
            InvalidateTLBPage(Base + Off);
        }
    } else {
        InvalidateTLBPage(VirtAddr);
    }

    RETURN(SUCCESS);
}

STATIC VOID PagingUnmapPageLocked(UINT64 *RootTable, UINT64 VirtAddr) {
    if (!RootTable) return;
    if (!IS_PAGE_ALIGNED(VirtAddr)) return;

    PageWalk W;
    if (!WalkExisting(RootTable, VirtAddr, &W)) return;

    if (W.Pt) {
        W.Pt[PT_INDEX_4(VirtAddr)] = 0;
        InvalidateTLBPage(VirtAddr);
    } else if (W.Pd && (W.Entry & PTE_HUGE)) {
        W.Pd[PD_INDEX_4(VirtAddr)] = 0;
        UINT64 Base = VirtAddr & ~(PAGE_SIZE_2M - 1);
        for (UINT64 Off = 0; Off < PAGE_SIZE_2M; Off += PAGE_SIZE) {
            InvalidateTLBPage(Base + Off);
        }
    } else if (W.Pdpt && (W.Entry & PTE_HUGE)) {
        W.Pdpt[PDPT_INDEX_4(VirtAddr)] = 0;
        UINT64 Base = VirtAddr & ~(PAGE_SIZE_1G - 1);
        for (UINT64 Off = 0; Off < PAGE_SIZE_1G; Off += PAGE_SIZE) {
            InvalidateTLBPage(Base + Off);
        }
    }
}

STATIC INT PagingMapRangeLocked(UINT64 *RootTable, UINT64 VirtStart,
                                 UINT64 PhysStart, USIZE Size, UINT64 Flags) {
    if (!RootTable) RETURN(NO_OBJECT);
    if (Size == 0) RETURN(INCORRECT_VALUE);

    UINT64 VirtBegin = VirtStart & ~(PAGE_SIZE - 1);
    UINT64 VirtEnd   = (VirtStart + Size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    UINT64 Phys      = PhysStart & ~(PAGE_SIZE - 1);

    for (UINT64 V = VirtBegin; V < VirtEnd; V += PAGE_SIZE) {
        INT Rc = PagingMapPageLocked(RootTable, V, Phys, Flags);
        if (Rc != SUCCESS) RETURN(Rc);
        Phys += PAGE_SIZE;
    }
    RETURN(SUCCESS);
}

STATIC VOID PagingUnmapRangeLocked(UINT64 *RootTable, UINT64 VirtStart, USIZE Size) {
    if (!RootTable || Size == 0) return;

    UINT64 VirtBegin = VirtStart & ~(PAGE_SIZE - 1);
    UINT64 VirtEnd   = (VirtStart + Size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    for (UINT64 V = VirtBegin; V < VirtEnd; V += PAGE_SIZE) {
        PagingUnmapPageLocked(RootTable, V);
    }
}

STATIC INT PagingMapAnonUserLocked(UINT64 *RootTable, UINT64 VirtAddr,
                                    USIZE Size, UINT64 Flags) {
    if (!RootTable || Size == 0) RETURN(INCORRECT_VALUE);
    if (!IS_PAGE_ALIGNED(VirtAddr)) RETURN(INCORRECT_VALUE);

    Flags |= PTE_USER | PTE_PRESENT;

    USIZE Mapped = 0;
    while (Mapped < Size) {
        VOID *PagePhys = PhysAllocAllocatePage(PhysAllocGet());
        if (!PagePhys) {
            // Roll back pages that were successfully mapped.
            for (USIZE U = 0; U < Mapped; U += PAGE_SIZE) {
                UINT64 P = PagingLookupVirt(RootTable, VirtAddr + U);
                if (P) {
                    PagingUnmapPageLocked(RootTable, VirtAddr + U);
                    PhysAllocFreePage(PhysAllocGet(),
                                      (VOID*)(P & ~(PAGE_SIZE - 1)));
                }
            }
            RETURN(NO_MEMORY);
        }

        UINT64 Phys = (UINT64)PagePhys;
        MemSet((VOID*)PhysToVirt(Phys), 0, PAGE_SIZE);

        if (PagingMapPageLocked(RootTable, VirtAddr + Mapped, Phys, Flags) != SUCCESS) {
            PhysAllocFreePage(PhysAllocGet(), PagePhys);
            for (USIZE U = 0; U < Mapped; U += PAGE_SIZE) {
                UINT64 P = PagingLookupVirt(RootTable, VirtAddr + U);
                if (P) {
                    PagingUnmapPageLocked(RootTable, VirtAddr + U);
                    PhysAllocFreePage(PhysAllocGet(),
                                      (VOID*)(P & ~(PAGE_SIZE - 1)));
                }
            }
            RETURN(NO_MEMORY);
        }

        Mapped += PAGE_SIZE;
    }
    RETURN(SUCCESS);
}

// ============================================================================
// Public map/unmap
// ============================================================================

INT PagingMapPage(UINT64 *RootTable, UINT64 VirtAddr, UINT64 PhysAddr, UINT64 Flags) {
    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);
    INT Rc = PagingMapPageLocked(RootTable, VirtAddr, PhysAddr, Flags);
    SpinLockReleaseIrq(&GPagingLock, F);
    return Rc;
}

VOID PagingUnmapPage(UINT64 *RootTable, UINT64 VirtAddr) {
    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);
    PagingUnmapPageLocked(RootTable, VirtAddr);
    SpinLockReleaseIrq(&GPagingLock, F);
}

INT PagingMapRange(UINT64 *RootTable, UINT64 VirtStart, UINT64 PhysStart,
                    USIZE Size, UINT64 Flags) {
    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);
    INT Rc = PagingMapRangeLocked(RootTable, VirtStart, PhysStart, Size, Flags);
    SpinLockReleaseIrq(&GPagingLock, F);
    return Rc;
}

VOID PagingUnmapRange(UINT64 *RootTable, UINT64 VirtStart, USIZE Size) {
    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);
    PagingUnmapRangeLocked(RootTable, VirtStart, Size);
    SpinLockReleaseIrq(&GPagingLock, F);
}

INT PagingMapAnonUser(UINT64 *RootTable, UINT64 VirtAddr, USIZE Size, UINT64 Flags) {
    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);
    INT Rc = PagingMapAnonUserLocked(RootTable, VirtAddr, Size, Flags);
    SpinLockReleaseIrq(&GPagingLock, F);
    return Rc;
}

// Map a user region into a *new* page table, backing it with fresh physical
// pages. PhysStart is ignored; every page is allocated separately.
INT PagingMapUserRegion(UINT64 *RootTable, VOID *Addr, USIZE Size) {
    UINT64 Virt = (UINT64)Addr;
    UINT64 Flags = PTE_USER | PTE_WRITABLE | PTE_NO_EXEC;
    return PagingMapAnonUser(RootTable, Virt, Size, Flags);
}

VOID PagingUnmapUserRegion(UINT64 *RootTable, VOID *Addr, USIZE Size) {
    PagingUnmapRange(RootTable, (UINT64)Addr, Size);
}

// ============================================================================
// User address space create / destroy
// ============================================================================

UINT64 *PagingCreateUserAddressSpace(VOID) {
    UINT64 *KernelRoot = PagingGetKernelRoot();
    if (!KernelRoot) return NULLPTR;

    UINT64 *RootPhys = (UINT64*)PhysAllocAllocatePage(PhysAllocGet());
    if (!RootPhys) return NULLPTR;

    UINT64 *Root = (UINT64*)PhysToVirt((UINT64)RootPhys);
    MemSet(Root, 0, PAGE_SIZE);

    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);

    if (PagingIs5Level()) {
        // In 5-level mode, the new root is a PML5. Its kernel half
        // (entries 256..511) is shared with the kernel PML5. Its
        // user half (entries 0..255) is entirely ours, so we must
        // allocate a fresh PML4 for PML5[0] (user addresses live
        // in the low half only).
        for (INT I = 256; I < 512; I++) {
            Root[I] = KernelRoot[I] & ~PTE_USER;
        }

        UINT64 *UserPml4Phys = (UINT64*)PhysAllocAllocatePage(PhysAllocGet());
        if (!UserPml4Phys) {
            SpinLockReleaseIrq(&GPagingLock, F);
            PhysAllocFreePage(PhysAllocGet(), RootPhys);
            return NULLPTR;
        }
        UINT64 *UserPml4 = (UINT64*)PhysToVirt((UINT64)UserPml4Phys);
        MemSet(UserPml4, 0, PAGE_SIZE);

        Root[0] = ((UINT64)UserPml4Phys & PAGE_MASK) |
                  PTE_PRESENT | PTE_WRITABLE | PTE_USER;
    } else {
        // 4-level: root is a PML4, share the kernel half.
        for (INT I = 256; I < 512; I++) {
            Root[I] = KernelRoot[I] & ~PTE_USER;
        }
    }

    SpinLockReleaseIrq(&GPagingLock, F);
    return Root;
}

// Recursively free one page-table subtree.
//
// Level:
//   1 = PT   (leaf entries are 4K pages)
//   2 = PD   (leaf entries may be 2M pages)
//   3 = PDPT (leaf entries may be 1G pages)
//   4 = PML4
//   5 = PML5
//
// The function frees every physical page referenced by the subtree and
// the subtree's own tables, but does NOT free the top-level table passed
// in (the caller owns it).
STATIC VOID PagingFreeTable(UINT64 *Table, UINT8 Level) {
    if (!Table) return;

    for (INT I = 0; I < 512; I++) {
        UINT64 Entry = Table[I];
        if (!(Entry & PTE_PRESENT)) continue;

        BOOL IsHuge = (Entry & PTE_HUGE) != 0;

        if (Level == 1) {
            // Leaf 4K page.
            PhysAllocFreePage(PhysAllocGet(), (VOID*)(Entry & PAGE_MASK));
        } else if (IsHuge) {
            // Huge mapping at level 2 (2M) or level 3 (1G).
            UINT64 PageSize = (Level == 2) ? PAGE_SIZE_2M : PAGE_SIZE_1G;
            UINT64 Base = Entry & HUGE_PAGE_MASK;
            UINT64 Count = PageSize / PAGE_SIZE;
            for (UINT64 P = 0; P < Count; P++) {
                PhysAllocFreePage(PhysAllocGet(), (VOID*)(Base + P * PAGE_SIZE));
            }
        } else {
            // Intermediate table: recurse, then free the table page.
            UINT64 *Child = (UINT64*)PhysToVirtPtr((VOID*)(Entry & PAGE_MASK));
            PagingFreeTable(Child, (UINT8)(Level - 1));
            PhysAllocFreePage(PhysAllocGet(), (VOID*)VirtToPhysPtr(Child));
        }
    }
}

VOID PagingDestroyUserAddressSpace(UINT64 *RootTable) {
    if (!RootTable) return;

    // The kernel half (entries 256..511) is shared with the kernel root
    // and must not be touched. Only the low half is ours.
    //
    // In 5-level mode, PML5[0] points to a dedicated user PML4 that must
    // also be freed.

    if (PagingIs5Level()) {
        UINT64 Entry0 = RootTable[0];
        if (Entry0 & PTE_PRESENT) {
            UINT64 *UserPml4 = (UINT64*)PhysToVirtPtr((VOID*)(Entry0 & PAGE_MASK));
            PagingFreeTable(UserPml4, 4);
            PhysAllocFreePage(PhysAllocGet(), (VOID*)VirtToPhysPtr(UserPml4));
        }
    } else {
        for (INT I = 0; I < 256; I++) {
            UINT64 Entry = RootTable[I];
            if (!(Entry & PTE_PRESENT)) continue;

            UINT64 *Pdpt = (UINT64*)PhysToVirtPtr((VOID*)(Entry & PAGE_MASK));
            PagingFreeTable(Pdpt, 3);
            PhysAllocFreePage(PhysAllocGet(), (VOID*)VirtToPhysPtr(Pdpt));
        }
    }

    PhysAllocFreePage(PhysAllocGet(), (VOID*)VirtToPhysPtr(RootTable));
}

// ============================================================================
// Safe copies to/from user
// ============================================================================

INT PagingCopyToUser(UINT64 *RootTable, UINT64 Dest, CONST VOID *Src, USIZE Size) {
    if (!RootTable || !Src || Size == 0) RETURN(INCORRECT_VALUE);
    if (!PagingIsUserAddress(Dest)) RETURN(INCORRECT_VALUE);
    if (!PagingIsUserAddress(Dest + Size - 1)) RETURN(INCORRECT_VALUE);
    
    CONST UINT8 *S = (CONST UINT8 *)Src;
    UINT64 Cur = Dest;
    USIZE  Left = Size;
    
    while (Left) {
        PagingLookupResult R = PagingLookupVirtEx(RootTable, Cur);
        if (!R.Present) RETURN(NO_OBJECT);
        if (!(R.Flags & PTE_USER)) RETURN(PERMISSION_DENIED);
        
        // === COW BREAK ===
        // If the page is read-only, we need to copy it and make it writable.
        // This is the same logic as in HandleUserPageFault.
        if (!(R.Flags & PTE_WRITABLE)) {
            if (R.PageSize != PAGE_SIZE) RETURN(PERMISSION_DENIED);
            
            VOID *NewPhys = PhysAllocAllocatePage(PhysAllocGet());
            if (!NewPhys) RETURN(NO_MEMORY);
            
            VOID *NewVirt = (VOID *)PhysToVirt((UINT64)NewPhys);
            VOID *OldVirt = (VOID *)PhysToVirt(R.Phys & ~(UINT64)(PAGE_SIZE - 1));
            MemCpy(NewVirt, OldVirt, PAGE_SIZE);
            
            UINT64 PageAddr = Cur & ~(UINT64)(PAGE_SIZE - 1);
            UINT64 Flags = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
            if (R.Flags & PTE_NO_EXEC) Flags |= PTE_NO_EXEC;
            
            PagingUnmapPage(RootTable, PageAddr);
            if (PagingMapPage(RootTable, PageAddr, (UINT64)NewPhys, Flags) != SUCCESS) {
                PhysAllocFreePage(PhysAllocGet(), NewPhys);
                RETURN(IO_ERROR);
            }
            
            // Drop the shared ref on the old page
            PhysAllocPageUnref(PhysAllocGet(), 
                (VOID *)(R.Phys & ~(UINT64)(PAGE_SIZE - 1)));
            
            // Re-lookup to get the new physical address
            R = PagingLookupVirtEx(RootTable, Cur);
            if (!R.Present || !(R.Flags & PTE_WRITABLE)) RETURN(IO_ERROR);
        }
        
        UINT64 Off   = Cur & (R.PageSize - 1);
        USIZE  Chunk = (USIZE)(R.PageSize - Off);
        if (Chunk > Left) Chunk = Left;
        
        MemCpy((VOID*)PhysToVirt(R.Phys), S, Chunk);
        Cur  += Chunk;
        S    += Chunk;
        Left -= Chunk;
    }
    RETURN(SUCCESS);
}

INT PagingCopyFromUser(UINT64 *RootTable, VOID *Dest, UINT64 Src, USIZE Size) {
    if (!RootTable || !Dest || Size == 0) RETURN(INCORRECT_VALUE);

    if (!PagingIsUserAddress(Src)) RETURN(INCORRECT_VALUE);
    if (!PagingIsUserAddress(Src + Size - 1)) RETURN(INCORRECT_VALUE);

    UINT8 *D = (UINT8 *)Dest;
    UINT64 Cur = Src;
    USIZE  Left = Size;

    while (Left) {
        PagingLookupResult R = PagingLookupVirtEx(RootTable, Cur);
        if (!R.Present) RETURN(NO_OBJECT);

        // Reading from userspace requires a user mapping (writability
        // is irrelevant for a read).
        if (!(R.Flags & PTE_USER)) RETURN(PERMISSION_DENIED);

        UINT64 Off   = Cur & (R.PageSize - 1);
        USIZE  Chunk = (USIZE)(R.PageSize - Off);
        if (Chunk > Left) Chunk = Left;

        MemCpy(D, (CONST VOID*)PhysToVirt(R.Phys), Chunk);

        D    += Chunk;
        Cur  += Chunk;
        Left -= Chunk;
    }
    RETURN(SUCCESS);
}

INT PagingCloneUserCOW(UINT64 *ParentRoot, UINT64 *ChildRoot) {
    if (!ParentRoot || !ChildRoot) return INCORRECT_VALUE;
    if (PagingIs5Level()) return NOT_SUPPORTED;

    UINTPTR F = SpinLockAcquireIrq(&GPagingLock);

    struct RollbackEntry {
        UINT64 *Pt;
        UINT32  E;
        UINT32  D;
        UINT32  P;
        UINT32  Top;
        UINT64  OldLeaf;
    };
    
    #define ROLLBACK_MAX 1024
    struct RollbackEntry Rollback[ROLLBACK_MAX];
    UINT32 RollbackCount = 0;

    for (UINT32 Top = 0; Top < 256; Top++) {
        UINT64 TopEntry = ParentRoot[Top];
        if (!(TopEntry & PTE_PRESENT)) continue;
        UINT64 *Pdpt = (UINT64 *)PhysToVirtPtr((VOID *)(TopEntry & PAGE_MASK));

        for (UINT32 P = 0; P < 512; P++) {
            UINT64 PEntry = Pdpt[P];
            if (!(PEntry & PTE_PRESENT)) continue;
            if (PEntry & PTE_HUGE) goto RollbackAndReturn;
            UINT64 *Pd = (UINT64 *)PhysToVirtPtr((VOID *)(PEntry & PAGE_MASK));

            for (UINT32 D = 0; D < 512; D++) {
                UINT64 DEntry = Pd[D];
                if (!(DEntry & PTE_PRESENT)) continue;
                if (DEntry & PTE_HUGE) goto RollbackAndReturn;
                UINT64 *Pt = (UINT64 *)PhysToVirtPtr((VOID *)(DEntry & PAGE_MASK));

                for (UINT32 E = 0; E < 512; E++) {
                    UINT64 Leaf = Pt[E];
                    if (!(Leaf & PTE_PRESENT)) continue;
                    
                    UINT64 Virt = ((UINT64)Top << 39) | ((UINT64)P << 30) |
                                  ((UINT64)D << 21) | ((UINT64)E << 12);
                    
                    if (Virt >= USER_ADDR_LIMIT) continue;
                    
                    if (!(Leaf & PTE_USER)) continue;
                    
                    UINT64 Phys = Leaf & PAGE_MASK;

                    if (RollbackCount < ROLLBACK_MAX) {
                        Rollback[RollbackCount].Pt      = Pt;
                        Rollback[RollbackCount].E       = E;
                        Rollback[RollbackCount].D       = D;
                        Rollback[RollbackCount].P       = P;
                        Rollback[RollbackCount].Top     = Top;
                        Rollback[RollbackCount].OldLeaf = Leaf;
                        RollbackCount++;
                    } else {
                        StdErrPrintf("paging: COW rollback overflow\n");
                    }
                    
                    PhysAllocPageRef(PhysAllocGet(), (VOID *)Phys);

                    UINT64 NewLeaf = (Leaf & ~PTE_WRITABLE) | PTE_PRESENT;
                    Pt[E] = NewLeaf;
                    
                    SmpFlushTLBPage(Virt);

                    INT Rc = PagingMapPageLocked(ChildRoot, Virt, Phys, NewLeaf);
                    if (Rc != SUCCESS) {
                        PhysAllocPageUnref(PhysAllocGet(), (VOID *)Phys);
                        goto RollbackAndReturn;
                    }
                }
            }
        }
    }

    SpinLockReleaseIrq(&GPagingLock, F);
    return SUCCESS;

RollbackAndReturn:
    for (UINT32 I = 0; I < RollbackCount; I++) {
        UINT64 *Pt      = Rollback[I].Pt;
        UINT32  E       = Rollback[I].E;
        UINT64  OldLeaf = Rollback[I].OldLeaf;

        UINT64 Virt = ((UINT64)Rollback[I].Top << 39) |
                      ((UINT64)Rollback[I].P   << 30) |
                      ((UINT64)Rollback[I].D   << 21) |
                      ((UINT64)Rollback[I].E   << 12);

        Pt[E] = OldLeaf;
        InvalidateTLBPage(Virt);
    }

    SpinLockReleaseIrq(&GPagingLock, F);
    return NO_MEMORY;
}
