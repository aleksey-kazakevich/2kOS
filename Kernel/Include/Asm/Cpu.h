#pragma once

#include <Types.h>

STATIC INLINE VOID LocalInterruptsDisable(VOID) {
    asm VOLATILE ("cli" : : : "memory");
}

STATIC INLINE VOID LocalInterruptsEnable(VOID) {
    asm VOLATILE ("sti" : : : "memory");
}

STATIC INLINE VOID Halt(VOID) {
    asm VOLATILE ("hlt");
}

STATIC INLINE UINT64 ReadTimeStampCounter(VOID) {
    UINT32 Lo, Hi;
    asm VOLATILE ("rdtsc" : "=a"(Lo), "=d"(Hi));
    return ((UINT64)Hi << 32) | Lo;
}

STATIC INLINE UINT64 ReadCr0(VOID) {
    UINT64 Val;
    asm VOLATILE("mov %%cr0, %0" : "=r"(Val));
    return Val;
}

STATIC INLINE VOID WriteCr0(UINT64 Val) {
    asm VOLATILE("mov %0, %%cr0" : : "r"(Val) : "memory");
}

STATIC INLINE UINT64 ReadCr3(VOID) {
    UINT64 Val;
    asm VOLATILE("mov %%cr3, %0" : "=r"(Val));
    return Val;
}

STATIC INLINE VOID WriteCr3(UINT64 Val) {
    asm VOLATILE("mov %0, %%cr3" : : "r"(Val) : "memory");
}

STATIC INLINE UINT64 ReadCr4(VOID) {
    UINT64 Val;
    asm VOLATILE("mov %%cr4, %0" : "=r"(Val));
    return Val;
}

STATIC INLINE VOID WriteCr4(UINT64 Val) {
    asm VOLATILE("mov %0, %%cr4" : : "r"(Val) : "memory");
}

STATIC INLINE UINT64 ReadRflags(VOID) {
    UINT64 Flags;
    asm VOLATILE("pushfq; popq %0" : "=g"(Flags));
    return Flags;
}

STATIC INLINE VOID WriteRflags(UINT64 Flags) {
    asm VOLATILE("pushq %0; popfq" : : "g"(Flags) : "memory", "cc");
}

STATIC INLINE VOID InvalidateTLBPage(UINT64 Addr) {
    asm VOLATILE("invlpg (%0)" : : "r"(Addr) : "memory");
}

STATIC INLINE VOID LoadIDT(VOID* Ptr) {
    asm VOLATILE("lidt (%0)" : : "r"(Ptr));
}

STATIC INLINE VOID LoadGDT(VOID* Ptr) {
    asm VOLATILE("lgdt (%0)" : : "r"(Ptr));
}

STATIC INLINE UINT64 ReadMSR(UINT32 Msr) {
    UINT32 Lo, Hi;
    asm VOLATILE("rdmsr" : "=a"(Lo), "=d"(Hi) : "c"(Msr));
    return ((UINT64)Hi << 32) | Lo;
}

STATIC INLINE VOID WriteMSR(UINT32 Msr, UINT64 Val) {
    UINT32 Lo = (UINT32)Val;
    UINT32 Hi = (UINT32)(Val >> 32);
    asm VOLATILE("wrmsr" : : "a"(Lo), "d"(Hi), "c"(Msr));
}

STATIC INLINE VOID Cpuid(UINT32 Code, UINT32 *Eax, UINT32 *Ebx, UINT32 *Ecx, UINT32 *Edx) {
    asm VOLATILE("cpuid"
                 : "=a"(*Eax), "=b"(*Ebx), "=c"(*Ecx), "=d"(*Edx)
                 : "a"(Code), "c"(0));
}

STATIC INLINE VOID CpuidLeaf(UINT32 Code, UINT32 Subleaf, UINT32 *Eax, UINT32 *Ebx, UINT32 *Ecx, UINT32 *Edx) {
    asm VOLATILE("cpuid"
                 : "=a"(*Eax), "=b"(*Ebx), "=c"(*Ecx), "=d"(*Edx)
                 : "a"(Code), "c"(Subleaf));
}

STATIC INLINE VOID CpuPause(VOID) {
    asm VOLATILE("pause");
}

STATIC INLINE BOOL CheckInterruptStatus(VOID) {
    UINT64 Flags;
    asm VOLATILE("pushfq; popq %0" : "=g"(Flags));
    return (Flags & 0x200) ? TRUE : FALSE;
}

STATIC INLINE VOID AsmFlushCacheRange(VOID *Addr, UINTN Size) {
    UINT8 *P = (UINT8 *)Addr;
    while (Size > 0) {
        __asm__ volatile("clflush (%0)" :: "r"(P) : "memory");
        P += 64;
        Size -= (Size >= 64) ? 64 : Size;
    }
    __asm__ volatile("sfence" ::: "memory");
}

STATIC INLINE UINTPTR SaveFlags(VOID) {
    UINTPTR Flags;
    asm VOLATILE("pushfq; pop %0" : "=r"(Flags)::"memory");
    return Flags;
}

STATIC INLINE VOID RestoreFlags(UINTPTR Flags) {
    asm VOLATILE("push %0; popfq" ::"r"(Flags) : "memory", "cc");
}

STATIC INLINE UINTPTR GetRbp(VOID) {
    UINTPTR Rbp;
    asm VOLATILE("mov %%rbp, %0" : "=r"(Rbp));
    return Rbp;
}

STATIC INLINE UINTPTR GetRip(VOID) {
    UINTPTR Rip;
    asm VOLATILE("call 1f; 1: pop %0" : "=r"(Rip));
    return Rip;
}

STATIC INLINE UINT64 ReadCr2(VOID) {
    UINT64 Val;
    asm VOLATILE("mov %%cr2, %0" : "=r"(Val));
    return Val;
}