#pragma once

#include <Types.h>

STATIC INLINE UINT8 MmioRead8(VOLATILE VOID* Addr) {
    return *(VOLATILE UINT8*)Addr;
}

STATIC INLINE UINT16 MmioRead16(VOLATILE VOID* Addr) {
    return *(VOLATILE UINT16*)Addr;
}

STATIC INLINE UINT32 MmioRead32(VOLATILE VOID* Addr) {
    return *(VOLATILE UINT32*)Addr;
}

STATIC INLINE UINT64 MmioRead64(VOLATILE VOID* Addr) {
    return *(VOLATILE UINT64*)Addr;
}

STATIC INLINE VOID MmioWrite8(VOLATILE VOID* Addr, UINT8 Value) {
    *(VOLATILE UINT8*)Addr = Value;
}

STATIC INLINE VOID MmioWrite16(VOLATILE VOID* Addr, UINT16 Value) {
    *(VOLATILE UINT16*)Addr = Value;
}

STATIC INLINE VOID MmioWrite32(VOLATILE VOID* Addr, UINT32 Value) {
    *(VOLATILE UINT32*)Addr = Value;
}

STATIC INLINE VOID MmioWrite64(VOLATILE VOID* Addr, UINT64 Value) {
    *(VOLATILE UINT64*)Addr = Value;
}

#define MmioRead(Addr) MmioRead32(Addr)
#define MmioWrite(Addr, Value) MmioWrite32(Addr, Value)