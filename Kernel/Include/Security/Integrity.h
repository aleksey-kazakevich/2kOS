#pragma once

#include <Types.h>
#include <Return.h>

#define INTEGRITY_MAX_REGIONS   256
#define INTEGRITY_NAME_MAX      48

/* One protected region. */
typedef struct {
    CONST CHAR *Name;       /* human-readable name for Fatal */
    UINT64      Addr;       /* virtual start address */
    UINT64      Length;     /* length in bytes */
    UINT8       Sha256[32]; /* reference SHA-256 */
    BOOL        Dynamic;    /* TRUE = content changes at runtime;
                             * such regions are skipped during the check */
} IntegrityRegion;

/*
 * Build.py is generated (tools/gen_kernel_hashes.py).
 * It resides in the .hashdata section.
 *
 * The array size is fixed (INTEGRITY_MAX_REGIONS), and any unused
 * elements are zeroed out. This is critical: the size of .hashdata must not
 * depend on the number of regions; otherwise, the .text section would shift
 * between build passes, rendering the hashes incorrect.
 */
__attribute__((section(".hashdata"), aligned(4096)))
EXTERN(IntegrityRegion, GKernelRegions[INTEGRITY_MAX_REGIONS]);

__attribute__((section(".hashdata")))
EXTERN(UINT32, GKernelRegionCount);

/* ========================================================================== */
/* API                                                                        */
/* ========================================================================== */

/* Once, during boot. It copies the reference data into a private .bss-based copy and validates the
 * addresses. If the region is malformed, it triggers a fatal error. */
VOID IntegrityInit(VOID);

/* Is the checker ready (TRUE after a successful IntegrityInit)? */
BOOL IntegrityIsReady(VOID);

/* Check one region by its index. Dynamic regions are skipped. */
INT IntegrityCheckRegion(UINT32 Index);

/* Check all non-empty regions. Used during self-test/debugging. */
INT IntegrityCheckAll(VOID);

/*
 * Incremental API for ksyschk.
 *
 * Large regions (.text) are split into fixed-size chunks.
 * ksyschk checks KSYSCHK_CHUNKS_PER_TICK chunks per tick,
 * a full pass — in (TotalChunks / K) ticks.
 */
UINT32 IntegrityGetChunkCount(VOID);
INT    IntegrityCheckChunk(UINT32 ChunkIndex);

/* For diagnostic purposes: return the region name by index, or "(invalid)". */
CONST CHAR *IntegrityRegionName(UINT32 Index);

/* Selftest: check all regions + run SHA-256 on a known vector.
 * Returns SUCCESS if everything is fine. */
INT IntegritySelfTest(VOID);