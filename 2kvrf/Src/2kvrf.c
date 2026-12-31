#include <Lib/String.h>
#include <Asm/Io.h>
#include <Fatal.h>
#include <Types.h>

extern CONST UINT8 GCanary[32];

__attribute__((section(".vrf_canary"), used, aligned(32)))
CONST UINT8 GVrfCanary[32] = {
    0x07, 0xc6, 0x4f, 0xed, 0xb1, 0x05, 0x63, 0x9f, 0x80, 0x21, 0x65, 0x9a, 0x6f, 0x76, 0x54, 0xc5, 0x19, 0x37, 0x67, 0x49, 0xad, 0x2f, 0x12, 0x8f, 0x5b, 0x2e, 0x7b, 0x66, 0x70, 0x71, 0x5f, 0xc6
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