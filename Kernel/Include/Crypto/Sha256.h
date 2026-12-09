#pragma once

#include <Types.h>

#define SHA256_HASH_SIZE    32
#define SHA256_BLOCK_SIZE   64

typedef struct {
    UINT32 State[8];
    UINT64 Count;
    UINT8  Buffer[SHA256_BLOCK_SIZE];
} Sha256Ctx;

VOID Sha256Init(Sha256Ctx *Ctx);
VOID Sha256Update(Sha256Ctx *Ctx, CONST UINT8 *Data, UINT32 Len);
VOID Sha256Final(Sha256Ctx *Ctx, UINT8 *OutHash);
VOID Sha256Hash(CONST UINT8 *Data, UINT32 Len, UINT8 *OutHash);
INT Sha256SelfTest(VOID);
