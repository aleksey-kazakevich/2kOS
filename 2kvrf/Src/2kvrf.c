#include <Lib/String.h>
#include <Asm/Io.h>
#include <Fatal.h>
#include <Types.h>

extern CONST UINT8 GCanary[32];

__attribute__((section(".vrf_canary"), used, aligned(32)))
CONST UINT8 GVrfCanary[32] = {
    0x15, 0xfa, 0x24, 0x9f, 0xd4, 0x78, 0xb4, 0xb1, 0x70, 0x1c, 0xc7, 0x49, 0x5c, 0x1e, 0x0f, 0xff, 0x39, 0x8d, 0x64, 0x95, 0xdb, 0x0e, 0x87, 0xaf, 0x13, 0x53, 0xae, 0x5f, 0x04, 0xe6, 0xf9, 0x23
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