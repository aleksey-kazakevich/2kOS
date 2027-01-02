#include <Lib/String.h>
#include <Asm/Io.h>
#include <Fatal.h>
#include <Types.h>

extern CONST UINT8 GCanary[32];

__attribute__((section(".vrf_canary"), used, aligned(32)))
CONST UINT8 GVrfCanary[32] = {
    0x22, 0x55, 0x7d, 0x19, 0x8c, 0x71, 0x45, 0x04, 0xa1, 0x07, 0x8c, 0x3c, 0xad, 0xd8, 0x18, 0x2c, 0x12, 0xca, 0xa1, 0x78, 0x0a, 0xb7, 0x1b, 0x3f, 0x02, 0x5e, 0xa9, 0xea, 0xf8, 0xd1, 0xdb, 0x2d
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