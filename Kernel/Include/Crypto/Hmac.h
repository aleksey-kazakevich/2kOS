#pragma once

#include <Crypto/Sha256.h>
#include <Types.h>

#define HMAC_SHA256_SIZE 32

/* HMAC-SHA256 */
VOID HmacSha256(const UINT8 *Key, UINT32 KeyLen,
                 const UINT8 *Data, UINT32 DataLen,
                 UINT8 *OutMac);
typedef struct {
    Sha256Ctx Inner;
    Sha256Ctx Outer;
    UINT8     KeyPad[SHA256_BLOCK_SIZE];
} HmacSha256Ctx;

VOID HmacSha256Init(HmacSha256Ctx *Ctx, const UINT8 *Key, UINT32 KeyLen);
VOID HmacSha256Update(HmacSha256Ctx *Ctx, const UINT8 *Data, UINT32 Len);
VOID HmacSha256Final(HmacSha256Ctx *Ctx, UINT8 *OutMac);

INT HmacSha256SelfTest(VOID);
