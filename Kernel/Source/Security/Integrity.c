#include <Security/Integrity.h>
#include <Crypto/Sha256.h>
#include <Lib/String.h>
#include <Mem/Paging.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Drivers/Com.h>
#include <Asm/Cpu.h>
#include <Return.h>
#include <Fatal.h>

#define INTEGRITY_CHUNK_SIZE   4096
#define INTEGRITY_MAX_CHUNKS   8192
#define INTEGRITY_CHUNK_MAGIC  0xC0DEFACE

typedef struct {
    UINT64 Addr;
    UINT32 Length;
    BOOL   Dynamic;
    UINT8  Expected[32];
    UINT32 FirstChunk;
    UINT32 ChunkCount;
} IntegrityPrivateRegion;

typedef struct {
    UINT64 Addr;
    UINT32 Length;
    UINT32 Magic;         /* canary: must be INTEGRITY_CHUNK_MAGIC */
    UINT8  Expected[32];
} IntegrityChunk;

STATIC IntegrityPrivateRegion GRegions[INTEGRITY_MAX_REGIONS];
STATIC UINT32                 GRegionCount = 0;

STATIC IntegrityChunk         GChunks[INTEGRITY_MAX_CHUNKS];
STATIC UINT32                 GChunkCount = 0;

STATIC BOOL                   GReady = FALSE;

/* ========================================================================== */
/* Helpers                                                                    */
/* ========================================================================== */

STATIC BOOL AddressInKernelHalf(UINT64 Addr, UINT64 Len) {
    if (Len == 0) RETURN(FALSE);
    if (Addr < 0xFFFF800000000000ULL) RETURN(FALSE);
    if (Addr + Len < Addr) RETURN(FALSE);
    if (Addr + Len > 0xFFFFFFFFFFFFFFFFULL) RETURN(FALSE);
    RETURN(TRUE);
}

STATIC ComDevice *IntegrityCom(VOID) {
    ComDevice *Com = ComGetDevice(COM1_PORT);
    if (!Com) Com = ComGetDefault();
    RETURN(Com);
}

STATIC VOID DumpHex8(ComDevice *Com, CONST CHAR *Label, CONST UINT8 *Data) {
    if (!Com) RETURN();
    ComPrintf(Com, "%s", Label);
    for (UINT32 K = 0; K < 8; K++) ComPrintf(Com, " %02x", Data[K]);
    ComPrintf(Com, "\n");
}

/* ========================================================================== */
/* Init                                                                       */
/* ========================================================================== */

VOID IntegrityInit(VOID) {
    if (GReady) RETURN();

    GRegionCount = 0;
    GChunkCount = 0;

    if (GKernelRegionCount == 0) {
        StdWarnPrintf("integrity: no regions (pass-1 build?)\n");
        GReady = FALSE;
        RETURN();
    }
    if (GKernelRegionCount > INTEGRITY_MAX_REGIONS) {
        Fatal("integrity: GKernelRegionCount > INTEGRITY_MAX_REGIONS");
    }

    for (UINT32 I = 0; I < GKernelRegionCount; I++) {
        IntegrityRegion *R = &GKernelRegions[I];

        if (R->Length == 0) continue;
        if (!AddressInKernelHalf(R->Addr, R->Length)) {
            Fatal("integrity: region outside kernel half (bad build?)");
        }

        IntegrityPrivateRegion *P = &GRegions[GRegionCount];
        P->Addr       = R->Addr;
        P->Length     = (UINT32)R->Length;
        P->Dynamic    = R->Dynamic;
        P->FirstChunk = GChunkCount;
        P->ChunkCount = 0;
        MemCpy(P->Expected, R->Sha256, 32);

        GRegionCount++;
    }

    for (UINT32 I = 0; I < GRegionCount; I++) {
        IntegrityPrivateRegion *P = &GRegions[I];
        if (P->Dynamic) continue;
        if (P->Length > INTEGRITY_CHUNK_SIZE) continue;

        if (GChunkCount >= INTEGRITY_MAX_CHUNKS) {
            Fatal("integrity: too many chunks");
        }
        IntegrityChunk *C = &GChunks[GChunkCount];
        C->Addr   = P->Addr;
        C->Length = P->Length;
        C->Magic  = INTEGRITY_CHUNK_MAGIC;
        MemCpy(C->Expected, P->Expected, 32);

        P->ChunkCount++;
        GChunkCount++;
    }

    GReady = TRUE;
    StdOutPrintf("integrity: %u region(s), %u chunk(s) ready\n",
                 GRegionCount, GChunkCount);
}

BOOL IntegrityIsReady(VOID) {
    RETURN(GReady);
}

/* ========================================================================== */
/* Checks                                                                     */
/* ========================================================================== */

CONST CHAR *IntegrityRegionName(UINT32 Index) {
    if (Index >= GRegionCount) return "(invalid)";
    IntegrityRegion *R = &GKernelRegions[Index];
    RETURN(R->Name ? R->Name : "(unnamed)");
}

INT IntegrityCheckRegion(UINT32 Index) {
    if (!GReady) RETURN(NOT_READY);
    if (Index >= GRegionCount) RETURN(INCORRECT_VALUE);

    IntegrityPrivateRegion *P = &GRegions[Index];
    if (P->Dynamic) RETURN(SUCCESS);
    if (P->Length > INTEGRITY_CHUNK_SIZE) RETURN(CHECK_ERROR);

    UINT8 Actual[32];
    Sha256Hash((CONST UINT8 *)P->Addr, (UINT32)P->Length, Actual);
    if (SecureMemCmp(Actual, P->Expected, 32) != 0) RETURN(CHECK_ERROR);
    RETURN(SUCCESS);
}

STATIC INT IntegrityCheckOneChunk(UINT32 Index) {
    if (Index >= GChunkCount) RETURN(INCORRECT_VALUE);

    IntegrityChunk *C = &GChunks[Index];

    /* canary check — если Magic испорчен, значит .bss перекрыт */
    if (C->Magic != INTEGRITY_CHUNK_MAGIC) {
        ComDevice *Com = IntegrityCom();
        if (Com) {
            ComPrintf(Com, "integrity: CANARY clobbered at chunk %u\n", Index);
            ComPrintf(Com, "  addr=0x%llx len=0x%x magic=0x%08x\n",
                      C->Addr, C->Length, C->Magic);
            ComFlush(Com);
        }
        RETURN(CHECK_ERROR);
    }

    UINT8 Actual[32];
    Sha256Hash((CONST UINT8 *)C->Addr, (UINT32)C->Length, Actual);

    if (SecureMemCmp(Actual, C->Expected, 32) != 0) {
        ComDevice *Com = IntegrityCom();
        if (Com) {
            ComPrintf(Com, "integrity: chunk %u MISMATCH @0x%llx len=0x%x\n",
                      Index, C->Addr, C->Length);
            DumpHex8(Com, "  exp:", C->Expected);
            DumpHex8(Com, "  act:", Actual);
            /* показать первые 8 байт из памяти */
            ComPrintf(Com, "  mem:");
            for (UINT32 K = 0; K < 8; K++)
                ComPrintf(Com, " %02x", *(VOLATILE UINT8 *)(C->Addr + K));
            ComPrintf(Com, "\n");
            ComFlush(Com);
        }
        RETURN(CHECK_ERROR);
    }
    RETURN(SUCCESS);
}

INT IntegrityCheckAll(VOID) {
    if (!GReady) RETURN(NOT_READY);

    for (UINT32 I = 0; I < GChunkCount; I++) {
        INT Rc = IntegrityCheckOneChunk(I);
        if (Rc != SUCCESS) RETURN(Rc);
    }
    RETURN(SUCCESS);
}

UINT32 IntegrityGetChunkCount(VOID) {
    RETURN(GChunkCount);
}

INT IntegrityCheckChunk(UINT32 ChunkIndex) {
    if (!GReady) RETURN(NOT_READY);
    RETURN(IntegrityCheckOneChunk(ChunkIndex));
}

/* ========================================================================== */
/* SelfTest                                                                   */
/* ========================================================================== */

INT IntegritySelfTest(VOID) {
    STATIC CONST UINT8 abc[3] = { 'a', 'b', 'c' };
    STATIC CONST UINT8 expected_abc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,
        0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,
        0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };

    UINT8 Digest[32];
    Sha256Ctx Ctx;
    Sha256Init(&Ctx);
    Sha256Update(&Ctx, abc, 3);
    Sha256Final(&Ctx, Digest);
    if (SecureMemCmp(Digest, expected_abc, 32) != 0) {
        ComDevice *Com = IntegrityCom();
        if (Com) {
            ComPrintf(Com, "integrity: SHA-256 self-test failed\n");
            DumpHex8(Com, "  exp:", expected_abc);
            DumpHex8(Com, "  act:", Digest);
            ComFlush(Com);
        }
        RETURN(CHECK_ERROR);
    }

    RETURN(IntegrityCheckAll());
}