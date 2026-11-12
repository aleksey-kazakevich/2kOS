#pragma once

#include <Lib/String.h>
#include <Types.h>

/*
 * MemoryAllocator — two-tier design.
 *
 * Tier 1: slab allocator for small objects (<= 512 bytes).
 *   - 9 size classes: 16, 32, 64, 96, 128, 192, 256, 384, 512.
 *   - per-CPU free-lists, no locks on the fast path.
 *   - a slab is one contiguous run of pages from PhysAlloc.
 *
 * Tier 2: global heap (buddy-ish first-fit with coalescing) for
 *   anything larger. Protected by GHeapLock. That lock is taken
 *   briefly: only around the block search/split/merge, never
 *   around I/O, never around memcpy of payload.
 *
 * Rule of thumb:
 *   - Anything that can be called from IRQ context (NetworkBuf,
 *     TcpSegment, KObj, VfsFile, small VFS metadata) MUST stay
 *     under 512 bytes. They do, by design.
 *   - MemoryFree never zeroes. Use MemoryFreeSecure for secrets.
 */

#define HEAP_CANARY_MAGIC   0xDEADBEEF
#define HEAP_INITIAL_SIZE   (32 * 1024 * 1024)

/* Small-object upper bound. Anything <= this goes to slab. */
#define SMALL_MAX           512

typedef struct {
    UINT32 CanaryValue;
    BOOL   Initialized;
} HeapCanary;

typedef struct {
    USIZE TotalManaged;
    USIZE UsedPayload;
    USIZE FreePayload;
    USIZE LargestFree;
    USIZE NumBlocks;
    USIZE NumUsed;
    USIZE NumFree;

    /* Slab stats */
    USIZE SlabAllocCount;
    USIZE SlabFreeCount;
    USIZE SlabBackingBytes;
} KMemoryStats;

INT    MemoryAllocatorInit(VOID);

VOID  *MemoryAllocate(USIZE Size);
VOID  *MemoryCallocate(USIZE NMemB, USIZE Size);
VOID  *MemoryReallocate(VOID *Ptr, USIZE NewSize);
VOID   MemoryFree(VOID *Ptr);

/*
 * MemoryFreeSecure — same as MemoryFree, but zeroes the payload
 * before returning it to the pool. Use this for keys, password
 * hashes, session tokens. Not for general use: it is ~100x more
 * expensive per byte than MemoryFree.
 */
VOID   MemoryFreeSecure(VOID *Ptr, USIZE KnownSize);

VOID  *MemoryAllocateAligned(USIZE Size, USIZE Alignment);
VOID   MemoryFreeAligned(VOID *Ptr);

VOID   GetKMemoryStats(KMemoryStats *Stats);

USIZE  MemoryGetHeapSize(VOID);
VOID  *MemoryGetHeapStart(VOID);