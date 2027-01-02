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
    BOOL Write   = (ErrorCode & PF_WRITE) != 0;
    BOOL InstrFetch = (ErrorCode & 0x10) != 0;

    if (!Present) {
        UINT64 PageAddr = FaultAddr & ~(UINT64)(PAGE_SIZE - 1);
        
        if (PagingLookupVirt(Current->PageTable, PageAddr) != 0) return -1;

        VOID *PhysPage = PhysAllocAllocatePage(PhysAllocGet());
        if (!PhysPage) return -1;
        
        MemSet((VOID *)PhysToVirt((UINT64)PhysPage), 0, PAGE_SIZE);
        
        UINT64 Flags = PTE_PRESENT | PTE_USER;
        if (Write) Flags |= PTE_WRITABLE;
        if (!Write && !InstrFetch) {
            Flags |= PTE_NO_EXEC;
        }
        
        if (PagingMapPage(Current->PageTable, PageAddr, (UINT64)PhysPage, Flags) == SUCCESS) {
            InvalidateTLBPage(PageAddr);
            return 0;
        } else {
            PhysAllocFreePage(PhysAllocGet(), PhysPage);
        }
    }

    return -1;
}

VOID PageFaultHandler(InterruptFrame *Frame) {
    UINT64 FaultAddr = ReadCr2();
    BOOL FromUser = (Frame->CS & 0x3) == 3;
    
    if (!FromUser && FaultAddr < 0x0000800000000000ULL) {
        FromUser = TRUE;
    }
    
    Task *Current = GetCurrentTask();
    if (FromUser && Current && Current->IsUser) {
        if (HandleUserPageFault(Current, FaultAddr, Frame->ErrorCode) == 0)
            return;
        SchedulerKill(Current->Pid);
        return;
    }
    FatalF("page fault", Frame);
    for (;;) Halt();
}
