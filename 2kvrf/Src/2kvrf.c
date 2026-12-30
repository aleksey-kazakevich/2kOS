#include <Lib/String.h>
#include <Asm/Io.h>
#include <Fatal.h>
#include <Types.h>

extern CONST UINT8 GCanary[32];

__attribute__((section(".vrf_canary"), used, aligned(32)))
CONST UINT8 GVrfCanary[32] = {
    0x99, 0xd3, 0xd5, 0x8a, 0xea, 0x0a, 0x23, 0xef, 0x17, 0xca, 0x4c, 0xa1, 0xd5, 0x7d, 0x05, 0x70, 0x3b, 0xd7, 0x04, 0xed, 0xc3, 0xb9, 0x54, 0x5c, 0x38, 0x96, 0xf7, 0xac, 0x0b, 0x73, 0xd3, 0xbf
};

extern UINT8 __kernel_start;
extern UINT8 __kernel_end;

STATIC VOID VrfPanic(VOID) {
    Fatal("incorrect kernel magic");

    __asm__ volatile ("cli; 1: hlt; jmp 1b");
}

STATIC VOID TriggerPf(VOID) {
    VOLATILE INT *Ptr = (VOLATILE INT *)0;
    *Ptr = 0xDEADBEEF;
}


STATIC VOID VrfReboot(VOID) {
    Outb(0x64, 0xFE);

    TriggerPf();
    
    __asm__ volatile ("cli; 1: hlt; jmp 1b");
}

__attribute__((section(".vrf"), used))
INT VrfVerify(VOID) {
    if (MemCmp(GCanary, GVrfCanary, 32) != 0) {
        VrfPanic();

        VrfReboot();
        return -1;
    }
    
    return 0;
}