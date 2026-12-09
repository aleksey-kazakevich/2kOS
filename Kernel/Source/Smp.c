#include <Drivers/Irq/Apic/Apic.h>
#include <Limine/LimineParse.h>
#include <Drivers/Cpu/Cpu.h>
#include <Limine/limine.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Time/Timer.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Scheduler.h>
#include <Io/StdErr.h>
#include <Io/StdOut.h>
#include <Hal/Irq.h>
#include <Basecon.h>
#include <Asm/Cpu.h>
#include <PerCpu.h>
#include <Return.h>
#include <Smp.h>
#include <Idt.h>
#include <Tss.h>

#define IA32_GS_BASE_MSR   0xC0000101
#define AP_STACK_SIZE      (16 * 1024)

STATIC VOLATILE UINT32 GApStarted = 0;
STATIC VOLATILE BOOL   GSmpReady   = FALSE;
VOLATILE UINT32 GCpuStopRequested = 0;
VOLATILE UINT32 GCpuHaltedCount   = 0;
VOLATILE UINT32 GCpuTotalCount    = 1;

typedef struct {
    UINT64             VirtAddr;     // 0 = flush all
    VOLATILE UINT32    PendingCount; // CPUs
    SpinLock           Lock;
} TlbFlushState;

STATIC TlbFlushState GTlbFlush = {0};

extern struct IdtPtr Idtp;
EXTERN(Timer, GTimer);

VOID NmiStopHandler(VOID) {
    __sync_fetch_and_add(&GCpuHaltedCount, 1);
    asm VOLATILE ("cli" ::: "memory");
    for (;;) {
        asm VOLATILE ("hlt" ::: "memory");
    }
}

STATIC VOID SmpSendNmiToAllButSelf(VOID) {
    UINT64 ApicBase = ReadMSR(IA32_APIC_BASE_MSR);
    BOOL X2 = (ApicBase & APIC_BASE_X2APIC) != 0;

    if (X2) {
        // x2APIC ICR: delivery=NMI(100b), shorthand=ALL_BUT_SELF(11b)
        UINT64 Icr = (4ULL << 8) | (3ULL << 18);
        WriteMSR(X2APIC_MSR_ICR, Icr);
        for (INT I = 0; I < 1000000; I++) {
            UINT64 V = ReadMSR(X2APIC_MSR_ICR);
            if (!(V & ICR_DELIVERY_PENDING)) break;
            CpuPause();
        }
    } else {
        HalIrqWriteLocal(LAPIC_ICR_HIGH, 0);
        HalIrqWriteLocal(LAPIC_ICR_LOW, (4 << 8) | (3 << 18));
        for (INT I = 0; I < 1000000; I++) {
            UINT32 V = HalIrqReadLocal(LAPIC_ICR_LOW);
            if (!(V & ICR_DELIVERY_PENDING)) break;
            CpuPause();
        }
    }
}

VOID StopOtherCpus(VOID) {
    if (__sync_lock_test_and_set(&GCpuStopRequested, 1)) return;

    asm VOLATILE ("cli" ::: "memory");

    SmpSendNmiToAllButSelf();

    UINT64 Start = ReadTimeStampCounter();
    UINT64 Timeout = 2000000000ULL;
    while (GCpuHaltedCount < GCpuTotalCount - 1) {
        if (ReadTimeStampCounter() - Start > Timeout) break;
        CpuPause();
    }
}

VOID StopCpus(VOID) {
    StopOtherCpus();
    __sync_fetch_and_add(&GCpuHaltedCount, 1);
    for (;;) asm VOLATILE ("hlt" ::: "memory");
}

/* ============================================================================
 * RESCHED IPI
 * ============================================================================ */

VOID SchedReschedIpiHandler(VOID) {
    PerCpu *Self = GetPerCpu();
    if (Self) {
        Self->NeedResched = TRUE;
        Self->IpiCount++;
    }
    ApicEoi();
}

VOID ApEntry(struct limine_mp_info *Info) {
    asm VOLATILE("mov %0, %%cr3" : : "r"(VirtToPhys((UINT64)PagingGetKernelRoot())) : "memory");

    UINT64 Cr0 = ReadCr0();
    Cr0 &= ~(1ULL << 2); Cr0 |= (1ULL << 1); Cr0 &= ~(1ULL << 3);
    WriteCr0(Cr0);
    UINT64 Cr4 = ReadCr4();
    Cr4 |= (1ULL << 9) | (1ULL << 10);
    WriteCr4(Cr4);
    asm VOLATILE ("fninit");

    PerCpu *Self = PerCpuGetByLapicId(Info->lapic_id);
    if (!Self) {
        for (;;) Halt();
    }

    if (ApicIsX2ApicMode()) {
        ApicEnableX2ApicLocal();
        Self->X2ApicMode = TRUE;
    }

    /* 1. GDT/GS. */
    WriteMSR(IA32_GS_BASE_MSR, (UINT64)(UINTPTR)Self);
    TssInitPerCpu(Self);

    /* 2. IDT & SYSCALL. */
    LoadIDT(&Idtp);
    SetupSyscall();

    /* 3. The scheduler is up to the timer. Creates an IdleTask. */
    SchedulerInitPerCpu(Self->CpuIndex);

    if (Self->IdleTask) {
        Self->CurrentTask = Self->IdleTask;
        Self->IdleTask->State = TASK_RUNNING;
    }

    /* 4. APIC + timer. TimerIsr is now safe. */
    HalIrqEnableLocal();
    HalIrqWriteLocal(LAPIC_TIMER_DIV, TIMER_DIV_16);
    HalIrqWriteLocal(LAPIC_LVT_TIMER, TIMER | TIMER_PERIODIC);
    HalIrqWriteLocal(LAPIC_TIMER_INITCNT, GTimer.InitCount);

    /* 5. Online, counter, print, IF=1. */
    Self->Online = TRUE;
    __sync_fetch_and_add(&GApStarted, 1);

    StdOutPrintf("smp: cpu %u (apic %u) online\n",
                  Self->CpuIndex, Self->LapicId);

    LocalInterruptsEnable();

    for (;;) Halt();
}

/* ============================================================================
 * SMP INIT
 * ============================================================================ */

INT SmpInit(VOID) {
    /* Fallback: No Limine MP */
    if (!LimineMpAvailable()) {
        StdWarnPrintf("smp: limine mp not available, uniprocessor mode\n");

        MemSet(&GPerCpu[0], 0, sizeof(PerCpu));
        GPerCpu[0].CpuIndex = 0;
        GPerCpu[0].LapicId  = ApicGetId();
        GPerCpu[0].IsBsp    = TRUE;
        GPerCpu[0].Online   = TRUE;
	GPerCpu[0].X2ApicMode = ApicIsX2ApicMode();
        SpinLockInit(&GPerCpu[0].Lock);
        GCpuCount = 1;

        WriteMSR(IA32_GS_BASE_MSR, (UINT64)(UINTPTR)&GPerCpu[0]);

        TssInitPerCpu(&GPerCpu[0]);

        /* IPI Vector registration */
        IdtSetGate(SCHED_RESCHED_IPI_VECTOR,
                   (VOID(*)())SchedReschedIpiHandler,
                   KERNEL_CODE_SEL, IDT_GATE_INT, 0);

        SchedulerInitPerCpu(0);

        GSmpReady = TRUE;
        RETURN(SUCCESS);
    }

    UINT64 Count = LimineMpCpuCount();
    UINT32 BspLapicId = LimineMpBspLapicId();

    if (Count == 0) {
        StdErrPrintf("smp: no cpus reported\n");
        RETURN(NO_OBJECT);
    }
    if (Count > MAX_CPUS) Count = MAX_CPUS;

    StdOutPrintf("smp: %llu cpu(s), bsp apic id %u\n",
                  Count, BspLapicId);

    MemSet(GPerCpu, 0, sizeof(GPerCpu));
    for (UINT64 I = 0; I < Count; I++) {
        struct limine_mp_info *Info = LimineMpCpu(I);
        if (!Info) continue;

        PerCpu *P = &GPerCpu[I];
        P->CpuIndex = (UINT32)I;
        P->LapicId  = Info->lapic_id;
        P->AcpiUid  = Info->processor_id;
        P->IsBsp    = (Info->lapic_id == BspLapicId);
        P->Online   = FALSE;
        SpinLockInit(&P->Lock);
    }
    GCpuCount = (UINT32)Count;

    PerCpu *Bsp = NULLPTR;
    for (UINT32 I = 0; I < GCpuCount; I++) {
        if (GPerCpu[I].IsBsp) { Bsp = &GPerCpu[I]; break; }
    }
    if (!Bsp) { Bsp = &GPerCpu[0]; Bsp->IsBsp = TRUE; }

    Bsp->Online = TRUE;
    Bsp->X2ApicMode = ApicIsX2ApicMode();
    WriteMSR(IA32_GS_BASE_MSR, (UINT64)(UINTPTR)Bsp);
    TssInitPerCpu(Bsp); 

    /* IPI vector registration (on BSP; AP will be inherited via idtp). */
    HalIrqInstallHandler(SCHED_RESCHED_IPI_VECTOR,
               (VOID(*)())SchedReschedIpiHandler, 0);

    /* Initializing the scheduler for BSP: InitTask in PRQ, IdleTask is there. */
    SchedulerInitPerCpu(Bsp->CpuIndex);

    /* Launching an AP. */
    for (UINT32 I = 0; I < GCpuCount; I++) {
    	if (GPerCpu[I].IsBsp) continue;
    	struct limine_mp_info *Info = LimineMpCpu(I);
    	if (!Info) continue;
    	__atomic_store_n(&Info->goto_address, ApEntry, __ATOMIC_SEQ_CST);
    	// We are waiting for AP to start
    	UINT64 Start = TimerTicks();
    	while (!GPerCpu[I].Online) {
            if ((TimerTicks() - Start) > TimerFreq() * 2) break;
            CpuPause();
    	}
    }

    /* We are waiting for the AP to start (5 sec timeout). */
    if (GCpuCount > 1) {
        UINT64 Start = TimerTicks();
        UINT64 Freq = TimerFreq();
        if (Freq == 0) Freq = 1000;
        UINT64 TimeoutTicks = Freq * 5;

        while (GApStarted < GCpuCount - 1) {
            if ((TimerTicks() - Start) > TimeoutTicks) {
                StdWarnPrintf("smp: timeout (%u/%u AP started)\n",
                              GApStarted, GCpuCount - 1);
                break;
            }
            CpuPause();
        }
    }

    GCpuTotalCount = GCpuCount;
    GCpuHaltedCount = 0;
    GCpuStopRequested = 0;
    
    SmpTlbFlushInit();

    StdOutPrintf("smp: %u/%u cpu(s) online\n",
                  GApStarted + 1, GCpuCount);

    GSmpReady = TRUE;
    RETURN(SUCCESS);
}

BOOL SmpIsReady(VOID) { return GSmpReady; }

UINT32 SmpGetOnlineCount(VOID) { return GApStarted + 1; }

INT SmpGetCpuInfo(UINT32 Index, SmpCpuInfo *Out) {
    if (!Out) RETURN(INCORRECT_VALUE);

    PerCpu *P = PerCpuGetByIndex(Index);
    if (!P) RETURN(NOT_FOUND);

    MemSet(Out, 0, sizeof(*Out));
    Out->CpuIndex      = P->CpuIndex;
    Out->LapicId       = P->LapicId;
    Out->AcpiUid       = P->AcpiUid;
    Out->Online        = P->Online ? 1 : 0;
    Out->IsBsp         = P->IsBsp  ? 1 : 0;
    Out->Idle          = P->Idle   ? 1 : 0;
    Out->Ticks         = P->Ticks;
    Out->IpiCount      = P->IpiCount;
    Out->Load          = __atomic_load_n(&P->Load, __ATOMIC_RELAXED);
    Out->MinVruntime   = P->MinVruntime;
    Out->RunQueueCount = P->RunQueueCount;

    if (P->CurrentTask) {
        Out->CurrentPid = (UINT32)P->CurrentTask->Pid;
        StrnCpy(Out->CurrentName, P->CurrentTask->Name,
                sizeof(Out->CurrentName) - 1);
    } else {
        Out->CurrentPid = 0xFFFFFFFFu;   /* none */
    }

    RETURN(SUCCESS);
}

UINT32 SmpGetCpuCount(VOID) {
    return PerCpuGetCount();
}

STATIC VOID TlbFlushIpiHandler(VOID) {
    TlbFlushState *St = &GTlbFlush;

    if (St->VirtAddr == 0) {
        __asm__ volatile (
            "mov %%cr3, %%rax\n\t"
            "mov %%rax, %%cr3\n\t"
            : /* no outputs */
            : /* no inputs */
            : "rax", "memory"
        );
    } else {
        InvalidateTLBPage(St->VirtAddr);
    }

    HalIrqEoi();

    __sync_fetch_and_sub(&St->PendingCount, 1);
}

VOID SmpTlbFlushInit(VOID) {
    SpinLockInit(&GTlbFlush.Lock);
    GTlbFlush.VirtAddr    = 0;
    GTlbFlush.PendingCount = 0;

    HalIrqInstallHandler(TLB_FLUSH_IPI_VECTOR,
                         (VOID (*)())TlbFlushIpiHandler, 0);
}

STATIC VOID TlbSendIpiToOthers(VOID) {
    UINT32 SelfLapic = HalIrqGetLocalApicId();

    if (ApicIsX2ApicMode()) {
        for (UINT32 I = 0; I < GCpuCount; I++) {
            PerCpu *P = &GPerCpu[I];
            if (!P->Online || P->LapicId == SelfLapic) continue;

            UINT64 Icr = ((UINT64)P->LapicId << 32) |
                         ((UINT64)TLB_FLUSH_IPI_VECTOR) |
                         (1ULL << 14);
            WriteMSR(X2APIC_MSR_ICR, Icr);

            for (UINT64 K = 0; K < 1000000ULL; K++) {
                if (!(ReadMSR(X2APIC_MSR_ICR) & ICR_DELIVERY_PENDING)) break;
                CpuPause();
            }
        }
    } else {
        for (UINT32 I = 0; I < GCpuCount; I++) {
            PerCpu *P = &GPerCpu[I];
            if (!P->Online || P->LapicId == SelfLapic) continue;

            HalIrqWriteLocal(LAPIC_ICR_HIGH, (UINT32)(P->LapicId << 24));
            HalIrqWriteLocal(LAPIC_ICR_LOW,
                             ((UINT32)TLB_FLUSH_IPI_VECTOR) |
                             (1 << 14));   // FIXED

            for (UINT32 K = 0; K < 1000000; K++) {
                UINT32 V = HalIrqReadLocal(LAPIC_ICR_LOW);
                if (!(V & ICR_DELIVERY_PENDING)) break;
                CpuPause();
            }
        }
    }
}

VOID SmpFlushTLBPage(UINT64 VirtAddr) {
    TlbFlushState *St = &GTlbFlush;
    UINTPTR F = SpinLockAcquireIrq(&St->Lock);

    St->VirtAddr     = VirtAddr;
    St->PendingCount = 0;

    UINT32 SelfLapic = HalIrqGetLocalApicId();
    for (UINT32 I = 0; I < GCpuCount; I++) {
        PerCpu *P = &GPerCpu[I];
        if (P->Online && P->LapicId != SelfLapic) {
            __sync_fetch_and_add(&St->PendingCount, 1);
        }
    }

    InvalidateTLBPage(VirtAddr);
    
    if (St->PendingCount > 0) {
        TlbSendIpiToOthers();

        UINT64 Start = ReadTimeStampCounter();
        UINT64 Timeout = 50000000ULL;
        while (__atomic_load_n(&St->PendingCount, __ATOMIC_ACQUIRE) > 0) {
            if (ReadTimeStampCounter() - Start > Timeout) {
                break;
            }
            CpuPause();
        }
    }

    St->VirtAddr = 0;
    SpinLockReleaseIrq(&St->Lock, F);
}

VOID SmpFlushTLBAll(VOID) {
    TlbFlushState *St = &GTlbFlush;
    UINTPTR F = SpinLockAcquireIrq(&St->Lock);

    St->VirtAddr     = 0;
    St->PendingCount = 0;

    UINT32 SelfLapic = HalIrqGetLocalApicId();
    for (UINT32 I = 0; I < GCpuCount; I++) {
        PerCpu *P = &GPerCpu[I];
        if (P->Online && P->LapicId != SelfLapic) {
            __sync_fetch_and_add(&St->PendingCount, 1);
        }
    }

    __asm__ volatile (
        "mov %%cr3, %%rax\n\t"
        "mov %%rax, %%cr3\n\t"
        : /* no outputs */
        : /* no inputs */
        : "rax", "memory"
    );

    if (St->PendingCount > 0) {
        TlbSendIpiToOthers();

        UINT64 Start = ReadTimeStampCounter();
        UINT64 Timeout = 50000000ULL;
        while (__atomic_load_n(&St->PendingCount, __ATOMIC_ACQUIRE) > 0) {
            if (ReadTimeStampCounter() - Start > Timeout) break;
            CpuPause();
        }
    }

    SpinLockReleaseIrq(&St->Lock, F);
}
