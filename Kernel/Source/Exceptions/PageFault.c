#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Scheduler.h>
#include <Io/StdErr.h>
#include <Asm/Cpu.h>
#include <Return.h>
#include <Fatal.h>

#define PF_PRESENT  0x1
#define PF_WRITE    0x2
#define PF_USER     0x4

STATIC INT HandleUserPageFault(Task *Current, UINT64 FaultAddr, UINT64 ErrorCode) {
    if (!Current || !Current->PageTable) return -1;
    if (FaultAddr >= 0x0000800000000000ULL) return -1;
    
    BOOL Present = (ErrorCode & PF_PRESENT) != 0;
    BOOL Write = (ErrorCode & PF_WRITE) != 0;
    
    // === COPY-ON-WRITE ===
    if (Present && Write) {
        PagingLookupResult R = PagingLookupVirtEx(Current->PageTable, FaultAddr);
        if (!R.Present || R.PageSize != PAGE_SIZE) return -1;
        if (R.Flags & PTE_WRITABLE) {
            InvalidateTLBPage(FaultAddr);
            return 0;
        }
        
        VOID *NewPhys = PhysAllocAllocatePage(PhysAllocGet());
        if (!NewPhys) return -1;
        
        VOID *NewVirt = (VOID *)PhysToVirt((UINT64)NewPhys);
        VOID *OldVirt = (VOID *)PhysToVirt(R.Phys & ~(UINT64)(PAGE_SIZE - 1));
        MemCpy(NewVirt, OldVirt, PAGE_SIZE);
        
        UINT64 PageAddr = FaultAddr & ~(UINT64)(PAGE_SIZE - 1);
        UINT64 Flags = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
        if (R.Flags & PTE_NO_EXEC) Flags |= PTE_NO_EXEC;
        
        PagingUnmapPage(Current->PageTable, PageAddr);
        INT MapRes = PagingMapPage(Current->PageTable, PageAddr, (UINT64)NewPhys, Flags);
        
        if (MapRes == SUCCESS) {
            PhysAllocPageUnref(PhysAllocGet(), (VOID *)(R.Phys & ~(UINT64)(PAGE_SIZE - 1)));
            InvalidateTLBPage(PageAddr);
            return 0;
        } else {
            PhysAllocFreePage(PhysAllocGet(), NewPhys);
        }
    }
    
    // === DEMAND-ZERO PAGE ===
    if (!Present) {
        UINT64 PageAddr = FaultAddr & ~(UINT64)(PAGE_SIZE - 1);
        if (PagingLookupVirt(Current->PageTable, PageAddr) != 0) return -1;
        
        VOID *PhysPage = PhysAllocAllocatePage(PhysAllocGet());
        if (!PhysPage) return -1;
        
        MemSet((VOID *)PhysToVirt((UINT64)PhysPage), 0, PAGE_SIZE);
        
        UINT64 Flags = PTE_PRESENT | PTE_USER;
        if (Write) Flags |= PTE_WRITABLE;
        if (!Write) Flags |= PTE_NO_EXEC;
        
        if (PagingMapPage(Current->PageTable, PageAddr, (UINT64)PhysPage, Flags) == SUCCESS) {
            InvalidateTLBPage(PageAddr);
            return 0;
        } else {
            PhysAllocFreePage(PhysAllocGet(), PhysPage);
        }
    }
    
    return -1;
}

STATIC INT HandleKernelPageFault(UINT64 FaultAddr, UINT64 ErrorCode) {
    Task *Current = GetCurrentTask();
    
    if (!Current || !Current->PageTable) return -1;
    if (FaultAddr >= 0x0000800000000000ULL) return -1;
    
    BOOL Present = (ErrorCode & PF_PRESENT) != 0;
    BOOL Write = (ErrorCode & PF_WRITE) != 0;
    
    if (Present && Write) {
        PagingLookupResult R = PagingLookupVirtEx(Current->PageTable, FaultAddr);
        if (!R.Present || R.PageSize != PAGE_SIZE) return -1;
        if (R.Flags & PTE_WRITABLE) {
            InvalidateTLBPage(FaultAddr);
            return 0;
        }
        
        VOID *NewPhys = PhysAllocAllocatePage(PhysAllocGet());
        if (!NewPhys) return -1;
        
        VOID *NewVirt = (VOID *)PhysToVirt((UINT64)NewPhys);
        VOID *OldVirt = (VOID *)PhysToVirt(R.Phys & ~(UINT64)(PAGE_SIZE - 1));
        MemCpy(NewVirt, OldVirt, PAGE_SIZE);
        
        UINT64 PageAddr = FaultAddr & ~(UINT64)(PAGE_SIZE - 1);
        UINT64 Flags = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
        if (R.Flags & PTE_NO_EXEC) Flags |= PTE_NO_EXEC;
        
        PagingUnmapPage(Current->PageTable, PageAddr);
        INT MapRes = PagingMapPage(Current->PageTable, PageAddr, (UINT64)NewPhys, Flags);
        
        if (MapRes == SUCCESS) {
            PhysAllocPageUnref(PhysAllocGet(), (VOID *)(R.Phys & ~(UINT64)(PAGE_SIZE - 1)));
            InvalidateTLBPage(PageAddr);
            return 0;
        } else {
            PhysAllocFreePage(PhysAllocGet(), NewPhys);
        }
    }
    
    if (!Present) {
        UINT64 PageAddr = FaultAddr & ~(UINT64)(PAGE_SIZE - 1);
        if (PagingLookupVirt(Current->PageTable, PageAddr) == 0) {
            VOID *PhysPage = PhysAllocAllocatePage(PhysAllocGet());
            if (PhysPage) {
                MemSet((VOID *)PhysToVirt((UINT64)PhysPage), 0, PAGE_SIZE);
                UINT64 Flags = PTE_PRESENT | PTE_USER;
                if (Write) Flags |= PTE_WRITABLE;
                if (!Write) Flags |= PTE_NO_EXEC;
                
                if (PagingMapPage(Current->PageTable, PageAddr, (UINT64)PhysPage, Flags) == SUCCESS) {
                    InvalidateTLBPage(PageAddr);
                    return 0;
                } else {
                    PhysAllocFreePage(PhysAllocGet(), PhysPage);
                }
            }
        }
    }
    
    return -1;
}

VOID PageFaultHandler(InterruptFrame *Frame) {
    UINT64 FaultAddr = ReadCr2();
    UINT64 ErrorCode = Frame->ErrorCode;
    BOOL FromUser = (Frame->CS & 0x3) == 3;
    Task *Current = GetCurrentTask();
    
    if (FromUser && Current && Current->IsUser) {
        INT Result = HandleUserPageFault(Current, FaultAddr, ErrorCode);
        if (Result == 0) return;
        SchedulerKill(Current->Pid);
        return;
    }
    
    if (!FromUser) {
        INT Result = HandleKernelPageFault(FaultAddr, ErrorCode);
        if (Result == 0) return;
        FatalF("page fault", Frame);
    }
    
    FatalF("page fault", Frame);
    for (;;) Halt();
}
