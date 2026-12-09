#pragma once

#include <Limine/LimineParse.h>
#include <Asm/Cpu.h>
#include <Types.h>

// ============================================================================
// Basic geometry
// ============================================================================

#define PAGE_SHIFT 12

// ============================================================================
// PTE flags (apply to every level, semantics differ per level)
// ============================================================================

#define PTE_PRESENT       (1ULL << 0)
#define PTE_WRITABLE      (1ULL << 1)
#define PTE_USER          (1ULL << 2)
#define PTE_WRITE_THROUGH (1ULL << 3)
#define PTE_CACHE_DISABLE (1ULL << 4)
#define PTE_ACCESSED      (1ULL << 5)
#define PTE_DIRTY         (1ULL << 6)
#define PTE_HUGE          (1ULL << 7)   // PS bit: 1GB (PDPT) or 2MB (PD)
#define PTE_GLOBAL        (1ULL << 8)
#define PTE_NO_EXEC       (1ULL << 63)

// ============================================================================
// Paging levels
// ============================================================================

#define PAGING_LEVEL_4 4
#define PAGING_LEVEL_5 5

// 4-level (48-bit VA)
#define PML4_SHIFT_4 39
#define PDPT_SHIFT_4 30
#define PD_SHIFT_4   21
#define PT_SHIFT_4   12

#define PML4_INDEX_4(Va) (((UINT64)(Va) >> PML4_SHIFT_4) & 0x1FF)
#define PDPT_INDEX_4(Va) (((UINT64)(Va) >> PDPT_SHIFT_4) & 0x1FF)
#define PD_INDEX_4(Va)   (((UINT64)(Va) >> PD_SHIFT_4)   & 0x1FF)
#define PT_INDEX_4(Va)   (((UINT64)(Va) >> PT_SHIFT_4)   & 0x1FF)

// 5-level (57-bit VA). Lower four levels are numerically identical to 4-level;
// only PML5 is new. We still define them explicitly for clarity.
#define PML5_SHIFT_5 48
#define PML4_SHIFT_5 39
#define PDPT_SHIFT_5 30
#define PD_SHIFT_5   21
#define PT_SHIFT_5   12

#define PML5_INDEX_5(Va) (((UINT64)(Va) >> PML5_SHIFT_5) & 0x1FF)
#define PML4_INDEX_5(Va) (((UINT64)(Va) >> PML4_SHIFT_5) & 0x1FF)
#define PDPT_INDEX_5(Va) (((UINT64)(Va) >> PDPT_SHIFT_5) & 0x1FF)
#define PD_INDEX_5(Va)   (((UINT64)(Va) >> PD_SHIFT_5)   & 0x1FF)
#define PT_INDEX_5(Va)   (((UINT64)(Va) >> PT_SHIFT_5)   & 0x1FF)

// ============================================================================
// Masks
// ============================================================================

// Physical address mask for a leaf entry (4KB page)
#define PAGE_MASK      0x000FFFFFFFFFF000ULL
// Physical address mask for a huge entry (2MB / 1GB)
#define HUGE_PAGE_MASK 0x000FFFFFFFE00000ULL

// Huge page sizes
#define PAGE_SIZE_2M   (1ULL << 21)
#define PAGE_SIZE_1G   (1ULL << 30)

// Highest canonical user address (lower half, 4/5 level compatible)
#define USER_ADDR_LIMIT 0x0000800000000000ULL

// ============================================================================
// User-space layout
// ============================================================================

#define USER_CODE_VADDR   0x0000000000400000ULL
#define USER_STACK_TOP    0x00007FFFFFF000ULL
#define USER_STACK_DEFAULT (16ULL * PAGE_SIZE)

#define USER_HEAP_START   0x0000000000600000ULL
#define USER_HEAP_GUARD   PAGE_SIZE
#define USER_HEAP_MAX     (USER_STACK_TOP - USER_STACK_DEFAULT - USER_HEAP_GUARD)

#define PAGE_ALIGN_UP(N)   (((USIZE)(N) + PAGE_SIZE - 1) & ~(USIZE)(PAGE_SIZE - 1))
#define PAGE_ALIGN_DOWN(N) ((USIZE)(N) & ~(USIZE)(PAGE_SIZE - 1))
#define IS_PAGE_ALIGNED(N) (((UINT64)(N) & (PAGE_SIZE - 1)) == 0)

// ============================================================================
// Paging state
// ============================================================================

typedef struct {
    UINT8   Level;         // 4 or 5
    UINT64 *RootTable;     // PML4 (4-level) or PML5 (5-level), HHDM pointer
    BOOL    Initialized;
} PagingState;

// Result of an extended virtual-to-physical lookup.
typedef struct {
    UINT64 Phys;      // physical address including the offset within the page
    UINT64 Flags;     // PTE flags (for a huge mapping: flags of the huge entry)
    UINT64 PageSize;  // PAGE_SIZE, PAGE_SIZE_2M or PAGE_SIZE_1G
    BOOL   Present;
} PagingLookupResult;

// ============================================================================
// CPU capability checks
// ============================================================================

STATIC INLINE BOOL CpuSupports5LevelPaging(VOID) {
    UINT32 Eax, Ebx, Ecx, Edx;
    Cpuid(0, &Eax, &Ebx, &Ecx, &Edx);
    if (Eax < 7) return FALSE;
    Cpuid(7, &Eax, &Ebx, &Ecx, &Edx);
    return (Ecx & (1U << 16)) != 0;    // CPUID.7.0:ECX[16] = LA57
}

STATIC INLINE BOOL CpuSupports4LevelPaging(VOID) {
    return TRUE;                        // all x86_64 CPUs
}

// ============================================================================
// Phys <-> Virt helpers (HHDM based)
// ============================================================================

STATIC INLINE UINT64 PhysToVirt(UINT64 Phys) {
    UINT64 HhdmOffset = LimineGetHHDMOffset();
    return Phys + HhdmOffset;
}

STATIC INLINE UINT64 VirtToPhys(UINT64 Virt) {
    UINT64 HhdmOffset = LimineGetHHDMOffset();
    return Virt - HhdmOffset;
}

STATIC INLINE VOID* PhysToVirtPtr(VOID *Phys) {
    return (VOID*)PhysToVirt((UINT64)Phys);
}

STATIC INLINE VOID* VirtToPhysPtr(VOID *Virt) {
    return (VOID*)VirtToPhys((UINT64)Virt);
}

// ============================================================================
// Public API
// ============================================================================

VOID     PagingInit(VOID);
UINT64  *PagingGetKernelRoot(VOID);
UINT8    PagingGetLevel(VOID);
VOID     PagingSwitch(UINT64 *RootTable);

// Basic lookup: returns phys + offset, or 0 if not mapped.
UINT64   PagingLookupVirt(UINT64 *RootTable, UINT64 VirtAddr);

// Extended lookup: returns phys, flags and page size.
PagingLookupResult PagingLookupVirtEx(UINT64 *RootTable, UINT64 VirtAddr);

// Convenience: HHDM pointer to the page containing VirtAddr, or NULLPTR.
VOID    *PagingUserVirtToPtr(UINT64 *RootTable, UINT64 VirtAddr);

// Map / unmap. VirtAddr must be page-aligned for single-page calls;
// MapRange aligns the start down and the end up.
INT      PagingMapPage(UINT64 *RootTable, UINT64 VirtAddr, UINT64 PhysAddr, UINT64 Flags);
INT      PagingMapRange(UINT64 *RootTable, UINT64 VirtStart, UINT64 PhysStart, USIZE Size, UINT64 Flags);
VOID     PagingUnmapPage(UINT64 *RootTable, UINT64 VirtAddr);
VOID     PagingUnmapRange(UINT64 *RootTable, UINT64 VirtStart, USIZE Size);

// User address spaces.
UINT64  *PagingCreateUserAddressSpace(VOID);
VOID     PagingDestroyUserAddressSpace(UINT64 *RootTable);
INT      PagingMapAnonUser(UINT64 *RootTable, UINT64 VirtAddr, USIZE Size, UINT64 Flags);
INT      PagingMapUserRegion(UINT64 *RootTable, VOID *Addr, USIZE Size);
VOID     PagingUnmapUserRegion(UINT64 *RootTable, VOID *Addr, USIZE Size);

// Safe copies to/from a user address space. These validate PTE_USER and
// (for writes) PTE_WRITABLE, and never touch kernel-mapped memory.
INT      PagingCopyToUser(UINT64 *RootTable, UINT64 Dest, CONST VOID *Src, USIZE Size);
INT      PagingCopyFromUser(UINT64 *RootTable, VOID *Dest, UINT64 Src, USIZE Size);

// ============================================================================
// Level helpers
// ============================================================================

STATIC INLINE BOOL PagingIs5Level(VOID) {
    return PagingGetLevel() == PAGING_LEVEL_5;
}

STATIC INLINE BOOL PagingIs4Level(VOID) {
    return PagingGetLevel() == PAGING_LEVEL_4;
}

// Index into the root table (PML4 for 4-level, PML5 for 5-level).
STATIC INLINE UINT64 PagingRootIndex(UINT64 Va) {
    return PagingIs5Level() ? PML5_INDEX_5(Va) : PML4_INDEX_4(Va);
}

// Index into the PML4 table (the second level in 5-level mode).
STATIC INLINE UINT64 PagingPml4Index(UINT64 Va) {
    return PML4_INDEX_4(Va);            // numerically identical in both modes
}

STATIC INLINE BOOL PagingIsUserAddress(UINT64 Addr) {
    return Addr < USER_ADDR_LIMIT;
}

/*
 * Clone the user half of ParentRoot into ChildRoot using copy-on-write.
 *
 * Every present 4K leaf page with PTE_USER is:
 *   - marked read-only in ParentRoot (PTE_WRITABLE cleared),
 *   - mapped read-only in ChildRoot at the same virtual address,
 *   - refcounted (PhysAllocPageRef) so that neither side frees it
 *     while the other still uses it.
 *
 * Shared / writable pages that the child must NOT inherit (kernel
 * mappings, huge pages) are not copied. Huge pages are rejected with
 * NOT_SUPPORTED until we add MAP_HUGETLB.
 *
 * 5-level paging is rejected with NOT_SUPPORTED for now (TODO).
 */
INT PagingCloneUserCOW(UINT64 *ParentRoot, UINT64 *ChildRoot);
