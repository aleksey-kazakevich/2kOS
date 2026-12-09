#pragma once

#include <Drivers/Com.h>
#include <Types.h>

STATIC INLINE UINT8 Inb(UINT16 Port)
{
    UINT8 Ret;
    asm VOLATILE("inb %1, %0" : "=a"(Ret) : "Nd"(Port));
    return Ret;
}

STATIC INLINE VOID Outb(UINT16 Port, UINT8 Data)
{
    asm VOLATILE("outb %0, %1" : : "a"(Data), "Nd"(Port));
}

STATIC INLINE UINT16 Inw(UINT16 Port)
{
    UINT16 Ret;
    asm VOLATILE("inw %1, %0" : "=a"(Ret) : "Nd"(Port));
    return Ret;
}

STATIC INLINE VOID Outw(UINT16 Port, UINT16 Data)
{
    asm VOLATILE("outw %0, %1" : : "a"(Data), "Nd"(Port));
}

STATIC INLINE UINT32 Inl(UINT16 Port)
{
    UINT32 Ret;
    asm VOLATILE("inl %1, %0" : "=a"(Ret) : "Nd"(Port));
    return Ret;
}

STATIC INLINE VOID Outl(UINT16 Port, UINT32 Data)
{
    asm VOLATILE("outl %0, %1" : : "a"(Data), "Nd"(Port));
}

STATIC INLINE VOID IoWait(VOID) {
    Outb(0x80, 0);  // Write to unused port 0x80 (POST card)
}

#define DEBUG_PORT 0xE9

STATIC INLINE VOID DebugPutChar(CHAR C) {
    Outb(DEBUG_PORT, C);  // QEMU debug port
}

STATIC INLINE VOID DebugPutString(CONST CHAR *Str) {
    while (*Str) {
        Outb(DEBUG_PORT, *Str++);
    }
}

STATIC INLINE VOID DebugPutHex(UINT64 Val) {
    CHAR Buf[17];
    CONST CHAR *Hex = "0123456789ABCDEF";
    Buf[16] = '\0';
    
    // Fill in strictly from end to beginning
    for (INT I = 15; I >= 0; I--) {
        Buf[I] = Hex[Val & 0xF]; // Take the least significant 4 bits
        Val >>= 4;               // Shift the number to the right
    }
    
    DebugPutString(Buf);
}

#define COMLOG(fmt, ...) do { if (ComGetDefault()) ComPrintf(ComGetDefault(), fmt "\n", ##__VA_ARGS__); } while(0)