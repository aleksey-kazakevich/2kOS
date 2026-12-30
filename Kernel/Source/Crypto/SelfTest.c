#include <Crypto/CryptoErr.h>
#include <Crypto/ChaCha20.h>
#include <Crypto/Sha256.h>
#include <Crypto/Hmac.h>
#include <Crypto/Rng.h>
#include <Lib/String.h>
#include <Io/StdErr.h>
#include <Io/StdOut.h>

STATIC INT TestChaCha20(VOID) {
    UINT8 Key[32] = {0};
    UINT8 Iv[12] = {0};
    UINT8 PlainText[64];
    UINT8 CipherText[64];
    UINT8 Decrypted[64];
    
    for (INT I = 0; I < 64; I++)
        PlainText[I] = 0;
    
    ChaCha20Ctx Ctx;
    ChaCha20Init(&Ctx, Key, Iv);
    ChaCha20Encrypt(&Ctx, PlainText, CipherText, 64);
    
    ChaCha20Init(&Ctx, Key, Iv);
    ChaCha20Decrypt(&Ctx, CipherText, Decrypted, 64);
    
    if (MemCmp(Decrypted, PlainText, 64) == 0)
        return CRYPTO_OK;
    return CRYPTO_ERR_HARDWARE_FAIL;
}

STATIC INT TestRng(VOID) {
    UINT8 Buf[256];
    INT NonZero = 0;
    
    RngGetRandomBytes(Buf, sizeof(Buf));
    
    for (INT I = 0; I < sizeof(Buf); I++) {
        if (Buf[I] != 0) NonZero++;
    }
    
    if (NonZero > 0)
        return CRYPTO_OK;
    return CRYPTO_ERR_HARDWARE_FAIL;
}

STATIC CONST struct {
    CONST CHAR *Name;
    INT (*Test)(VOID);
} Tests[] = {
#ifdef CONFIG_CRYPTO_CHACHA20
    {"ChaCha20", TestChaCha20},
#endif
#ifdef CONFIG_CRYPTO_RNG
    {"RNG",     TestRng},
#endif
#ifdef CONFIG_CRYPTO_SHA256
    {"SHA-256", Sha256SelfTest},
#endif
#ifdef CONFIG_CRYPTO_HMAC
    {"HMAC-SHA-256", HmacSha256SelfTest},
#endif
    {NULLPTR, NULLPTR}
};

INT CryptoSelfTest(VOID) {
    INT Passed = 0;
    INT Failed = 0;
    StdOutPrintf("crypto: running selftest...\n");
    for (INT I = 0; Tests[I].Name; I++) {
        if (Tests[I].Test() == CRYPTO_OK) {
            StdOutPrintf("  '%s' test passed\n", Tests[I].Name);
            Passed++;
        } else {
            StdErrPrintf("  '%s' test failed\n", Tests[I].Name);
            Failed++;
        }
    }
    return (Failed == 0) ? CRYPTO_OK : CRYPTO_ERR_HARDWARE_FAIL;
}
