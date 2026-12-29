#include <Drivers/Irq/Apic/Ioapic.h>
#include <Drivers/Irq/Apic/Apic.h>
#include <Drivers/Acpi/Acpi.h>
#include <Drivers/Acpi/Sci.h>
#include <Drivers/Chipset.h>
#include <Drivers/Power.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Mem/Paging.h>
#include <Time/Timer.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SpinLock.h>
#include <Asm/Mmio.h>
#include <Asm/Cpu.h>
#include <Hal/Irq.h>
#include <Asm/Io.h>
#include <Return.h>
#include <Idt.h>

// GPE registers (General Purpose Event)
#define ACPI_GPE0_BLK      0x00
#define ACPI_GPE1_BLK      0x01

// GPE status bits
#define ACPI_GPE_STATUS    0x00
#define ACPI_GPE_ENABLE    0x01

// PM1 status bits
#define ACPI_PM1_STATUS    0x00
#define ACPI_PM1_ENABLE    0x02
#define ACPI_PM1_CONTROL   0x04

// PM1 status bits
#define ACPI_PM1_PWRBTN    (1 << 8)   // Power button
#define ACPI_PM1_SLPBTN    (1 << 9)   // Sleep button
#define ACPI_PM1_RTC       (1 << 10)  // RTC alarm
#define ACPI_PM1_WAKE      (1 << 15)  // Wake event

// PM1 control bits
#define ACPI_PM1_SCI_EN    (1 << 0)   // Enable SCI
#define ACPI_PM1_BM_RLD    (1 << 1)   // Bus Master Reload
#define ACPI_PM1_GLOBAL_LOCK (1 << 2) // Global Lock
#define ACPI_PM1_SLP_TYP   (7 << 10)  // Sleep type
#define ACPI_PM1_SLP_EN    (1 << 13)  // Sleep enable

typedef struct {
    BOOL Initialized;
    BOOL Enabled;
    UINT32 Gsi;                      // GSI for SCI
    UINT8 Vector;                    // Interrupt vector
    UINT32 LastEvent;
    
    // Register addresses (virt)
    VOLATILE VOID *Pm1aStatus;       // PM1a Status Register
    VOLATILE VOID *Pm1aEnable;       // PM1a Enable Register
    VOLATILE VOID *Pm1bStatus;       // PM1b Status Register (optional)
    VOLATILE VOID *Pm1bEnable;       // PM1b Enable Register (optional)
    VOLATILE VOID *Pm1aControl;      // PM1a Control Register
    
    VOLATILE VOID *Gpe0Status;       // GPE0 Status
    VOLATILE VOID *Gpe0Enable;       // GPE0 Enable
    VOLATILE VOID *Gpe1Status;       // GPE1 Status (optional)
    VOLATILE VOID *Gpe1Enable;       // GPE1 Enable (optional)
    
    // GPE block sizes
    UINT8 Gpe0Len;
    UINT8 Gpe1Len;
    
    // For event waiting
    BOOL EventPending;
    UINT32 PendingEvent;
    SpinLock Lock;
} AcpiSciState;

STATIC AcpiSciState GAcpiSci = {0};

STATIC UINT32 AcpiSciReadReg(VOLATILE VOID *Addr, UINT8 Width) {
    if (!Addr) return 0;
    
    switch (Width) {
        case 0:  // System Memory
            return MmioRead32(Addr);
        case 1:  // System I/O
            return Inw((UINT16)(UINTPTR)Addr);
        default:
            return 0;
    }
}

STATIC VOID AcpiSciWriteReg(VOLATILE VOID *Addr, UINT8 Width, UINT32 Value) {
    if (!Addr) return;
    
    switch (Width) {
        case 0:  // System Memory
            MmioWrite32(Addr, Value);
            break;
        case 1:  // System I/O
            Outw((UINT16)(UINTPTR)Addr, (UINT16)Value);
            break;
    }
}

STATIC VOID AcpiSciParseRegisters(VOID) {
    Acpi *AcpiObj = AcpiGet();
    if (!AcpiObj || !AcpiObj->Fadt) {
        /* No FADT at all — try chipset PM. */
        goto ChipsetFallback;
    }

    FADT *Fadt = AcpiObj->Fadt;

    /* PM1a Status */
    UINT8 *Pm1aStatusBlk = Fadt->XPm1aEvtBlk;
    if (Pm1aStatusBlk[0] != 0) {
        UINT8 SpaceId = Pm1aStatusBlk[0];
        UINT64 Addr = *(UINT64*)(Pm1aStatusBlk + 4);
        if (SpaceId == 0) {
            GAcpiSci.Pm1aStatus = (VOLATILE VOID*)PhysToVirt(Addr);
        } else if (SpaceId == 1) {
            GAcpiSci.Pm1aStatus = (VOLATILE VOID*)(UINTPTR)Addr;
        }
        if (GAcpiSci.Pm1aStatus) {
            GAcpiSci.Pm1aEnable = (VOLATILE VOID*)((UINTPTR)GAcpiSci.Pm1aStatus + 2);
        }
    }

    /* PM1a Control */
    UINT8 *Pm1aCntBlk = Fadt->XPm1aCntBlk;
    if (Pm1aCntBlk[0] != 0) {
        UINT8 SpaceId = Pm1aCntBlk[0];
        UINT64 Addr = *(UINT64*)(Pm1aCntBlk + 4);
        if (SpaceId == 0) {
            GAcpiSci.Pm1aControl = (VOLATILE VOID*)PhysToVirt(Addr);
        } else if (SpaceId == 1) {
            GAcpiSci.Pm1aControl = (VOLATILE VOID*)(UINTPTR)Addr;
        }
    }
    
    if (!GAcpiSci.Pm1aStatus && Fadt->Pm1aEvtBlk != 0) {
        GAcpiSci.Pm1aStatus = (VOLATILE VOID*)(UINTPTR)Fadt->Pm1aEvtBlk;
        GAcpiSci.Pm1aEnable = (VOLATILE VOID*)(UINTPTR)(Fadt->Pm1aEvtBlk + (Fadt->Pm1EvtLen / 2));
    }

    if (!GAcpiSci.Pm1aControl && Fadt->Pm1aCntBlk != 0) {
        GAcpiSci.Pm1aControl = (VOLATILE VOID*)(UINTPTR)Fadt->Pm1aCntBlk;
    }


    /* GPE0 block */
    UINT8 *Gpe0Blk = Fadt->XGpe0Blk;
    if (Gpe0Blk[0] != 0) {
        UINT8 SpaceId = Gpe0Blk[0];
        UINT64 Addr = *(UINT64*)(Gpe0Blk + 4);
        if (SpaceId == 0) {
            GAcpiSci.Gpe0Status = (VOLATILE VOID*)PhysToVirt(Addr);
        } else if (SpaceId == 1) {
            GAcpiSci.Gpe0Status = (VOLATILE VOID*)(UINTPTR)Addr;
        }
        GAcpiSci.Gpe0Enable = (VOLATILE VOID*)((UINTPTR)GAcpiSci.Gpe0Status + 2);
        GAcpiSci.Gpe0Len = Fadt->XGpe0BlkLen;
    }

    /* GPE1 block */
    UINT8 *Gpe1Blk = Fadt->XGpe1Blk;
    if (Gpe1Blk[0] != 0 && Fadt->XGpe1BlkLen > 0) {
        UINT8 SpaceId = Gpe1Blk[0];
        UINT64 Addr = *(UINT64*)(Gpe1Blk + 4);
        if (SpaceId == 0) {
            GAcpiSci.Gpe1Status = (VOLATILE VOID*)PhysToVirt(Addr);
        } else if (SpaceId == 1) {
            GAcpiSci.Gpe1Status = (VOLATILE VOID*)(UINTPTR)Addr;
        }
        GAcpiSci.Gpe1Enable = (VOLATILE VOID*)((UINTPTR)GAcpiSci.Gpe1Status + 2);
        GAcpiSci.Gpe1Len = Fadt->XGpe1BlkLen;
    }

    /* If FADT gave us PM1a registers, we're good. */
    if (GAcpiSci.Pm1aStatus && GAcpiSci.Pm1aControl) return;

ChipsetFallback:
    /* Fallback: use chipset PM base if available. */
    if (ChipsetPmIsReady()) {
        UINT16 Base = ChipsetPmGetBase();
        if (Base) {
            StdOutPrintf("acpi/sci: using chipset PM base 0x%X "
                         "(FADT incomplete)\n", Base);
            /* PIIX3 PM register layout:
             *   +0x00 = PM1a_STS (2 bytes)
             *   +0x02 = PM1a_EN  (2 bytes)
             *   +0x04 = PM1a_CNT (2 bytes)
             */
            if (!GAcpiSci.Pm1aStatus)
                GAcpiSci.Pm1aStatus = (VOLATILE VOID*)(UINTPTR)(Base + 0x00);
            if (!GAcpiSci.Pm1aEnable)
                GAcpiSci.Pm1aEnable = (VOLATILE VOID*)(UINTPTR)(Base + 0x02);
            if (!GAcpiSci.Pm1aControl)
                GAcpiSci.Pm1aControl = (VOLATILE VOID*)(UINTPTR)(Base + 0x04);
        }
    }
}

VOID AcpiSciEnable(VOID) {
    if (!GAcpiSci.Initialized) return;
    if (GAcpiSci.Enabled) return;

    Acpi *AcpiObj = AcpiGet();
    if (AcpiObj && AcpiObj->Fadt && GAcpiSci.Pm1aControl) {
        UINT32 Val = AcpiSciReadReg(GAcpiSci.Pm1aControl, 1);
        if (!(Val & ACPI_PM1_SCI_EN) && AcpiObj->Fadt->SmiCmd && AcpiObj->Fadt->AcpiEnable) {
            Outb((UINT16)AcpiObj->Fadt->SmiCmd, AcpiObj->Fadt->AcpiEnable);
            for (INT I = 0; I < 1000; I++) {
                if (AcpiSciReadReg(GAcpiSci.Pm1aControl, 1) & ACPI_PM1_SCI_EN) break;
                IoWait();
            }
        }
        Val = AcpiSciReadReg(GAcpiSci.Pm1aControl, 1);
        AcpiSciWriteReg(GAcpiSci.Pm1aControl, 1, Val | ACPI_PM1_SCI_EN);
    }

    if (GAcpiSci.Pm1aStatus) {
        AcpiSciWriteReg(GAcpiSci.Pm1aStatus, 1, ACPI_PM1_PWRBTN | ACPI_PM1_SLPBTN);
    }
    if (GAcpiSci.Pm1aEnable) {
        UINT32 En = AcpiSciReadReg(GAcpiSci.Pm1aEnable, 1);
        En |= ACPI_PM1_PWRBTN | ACPI_PM1_SLPBTN;
        AcpiSciWriteReg(GAcpiSci.Pm1aEnable, 1, En);
    }

    IoapicUnmaskIrq(GAcpiSci.Gsi);

    GAcpiSci.Enabled = TRUE;
    StdOutPrintf("acpi: sci enabled (gsi=%d, vector=%d)\n",
                  GAcpiSci.Gsi, GAcpiSci.Vector);
}


VOID AcpiSciDisable(VOID) {
    if (!GAcpiSci.Initialized || !GAcpiSci.Enabled) return;
    
    // Disable SCI in PM1 Control
    if (GAcpiSci.Pm1aControl) {
        UINT32 Value = AcpiSciReadReg(GAcpiSci.Pm1aControl, 1);
        Value &= ~ACPI_PM1_SCI_EN;
        AcpiSciWriteReg(GAcpiSci.Pm1aControl, 1, Value);
    }
    
    // Mask interrupt
    IoapicMaskIrq(GAcpiSci.Gsi);
    
    GAcpiSci.Enabled = FALSE;
}

UINT32 AcpiSciGetStatus(VOID) {
    UINT32 Status = 0;
    if (GAcpiSci.Pm1aStatus) {
        Status |= AcpiSciReadReg(GAcpiSci.Pm1aStatus, 1) & 0xFFFF;
    }
    if (GAcpiSci.Pm1bStatus) {
        Status |= AcpiSciReadReg(GAcpiSci.Pm1bStatus, 1) & 0xFFFF;
    }
    return Status;
}

VOID AcpiSciClearStatus(UINT32 Status) {
    if (GAcpiSci.Pm1aStatus) {
        AcpiSciWriteReg(GAcpiSci.Pm1aStatus, 1, Status & 0xFFFF);
    }
    if (GAcpiSci.Pm1bStatus) {
        AcpiSciWriteReg(GAcpiSci.Pm1bStatus, 1, Status & 0xFFFF);
    }
    if (GAcpiSci.Gpe0Status) {
        AcpiSciWriteReg(GAcpiSci.Gpe0Status, 1, Status & 0xFFFF);
    }
}

BOOL AcpiSciIsPowerButtonPressed(VOID) {
    UINT32 Status = AcpiSciGetStatus();
    return (Status & ACPI_PM1_PWRBTN) != 0;
}

VOID AcpiSciHandler(VOID) {
    // Get status
    UINT32 Status = AcpiSciGetStatus();
    
    if (Status == 0) {
        // Spurious interrupt
        ApicEoi();
        return;
    }
    
    // Save status
    GAcpiSci.LastEvent = Status;
    
    // Clear status
    AcpiSciClearStatus(Status);
    
    // Process event
    if (Status & ACPI_PM1_PWRBTN) {
        StdOutPrintf("acpi: power button pressed!\n");
        ApicEoi();
        LocalInterruptsEnable();
        PowerShutdown();
    }
    
    SpinLockAcquire(&GAcpiSci.Lock);
    GAcpiSci.EventPending = TRUE;
    GAcpiSci.PendingEvent = Status;
    SpinLockRelease(&GAcpiSci.Lock);
    
    // EOI
    ApicEoi();
}

INT AcpiSciWaitEvent(UINT32 TimeoutMs) {
    UINT64 Start = TimerTicks();
    UINT64 Timeout = (UINT64)TimeoutMs * TimerFreq() / 1000;
    
    while (1) {
        SpinLockAcquire(&GAcpiSci.Lock);
        if (GAcpiSci.EventPending) {
            GAcpiSci.EventPending = FALSE;
            SpinLockRelease(&GAcpiSci.Lock);
            return SUCCESS;
        }
        SpinLockRelease(&GAcpiSci.Lock);
        
        if (TimeoutMs > 0 && (TimerTicks() - Start) >= Timeout) {
            return TIMEOUT;
        }
        CpuPause();
    }
}

UINT32 AcpiSciGetLastEvent(VOID) {
    return GAcpiSci.LastEvent;
}

EXTERN(VOID, AcpiSciIrq());

INT AcpiSciInit(VOID) {
    UINT32 Gsi, Flags;
    INT Result;

    if (GAcpiSci.Initialized) {
        RETURN(SUCCESS);
    }

    Acpi *AcpiObj = AcpiGet();
    if (!AcpiObj || !AcpiObj->Fadt) {
        StdErrPrintf("acpi: no FADT for SCI\n");
        RETURN(NO_OBJECT);
    }

    FADT *Fadt = AcpiObj->Fadt;

    UINT8 SciIrq = (UINT8)Fadt->SciInt;

    StdOutPrintf("acpi/sci: FADT SciInt=%u\n", SciIrq);

    if (SciIrq == 0) {
        StdErrPrintf("acpi: SCI GSI is 0\n");
        RETURN(INCORRECT_VALUE);
    }

    if (HalIrqResolve(SciIrq, &Gsi, &Flags) != SUCCESS) {
        Gsi = SciIrq;
        Flags = HAL_IRQ_FLAG_LEVEL_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_LOW;
    }

    GAcpiSci.Gsi = Gsi;
    GAcpiSci.Vector = 0x50;  // Using vector 0x50 for SCI

    StdOutPrintf("acpi/sci: resolved to GSI=%u, vector=0x%X\n", Gsi, GAcpiSci.Vector);

    if (Gsi == 1) {
        StdErrPrintf("acpi/sci: WARNING! SCI GSI conflicts with keyboard (GSI=1)\n");
        StdErrPrintf("acpi/sci: This will break PS/2 keyboard!\n");
    }

    // Parsing registers
    AcpiSciParseRegisters();

    if (!GAcpiSci.Pm1aStatus) {
        StdErrPrintf("acpi: no PM1a status register\n");
        RETURN(NO_OBJECT);
    }

    // Setting IDT
    IdtSetGate(GAcpiSci.Vector, (VOID(*)())AcpiSciIrq, KERNEL_CODE_SEL, IDT_GATE_INT, 0);

    // Setting IOAPIC via HAL
    Result = HalIrqRoute(Gsi, GAcpiSci.Vector, HalIrqGetLocalApicId(), Flags);
    if (Result != SUCCESS) {
        StdErrPrintf("acpi: HalIrqRoute failed (%d)\n", Result);
        RETURN(Result);
    }

    // Initializing spinlock
    SpinLockInit(&GAcpiSci.Lock);

    GAcpiSci.Initialized = TRUE;

    // Enable SCI
    AcpiSciEnable();

    StdOutPrintf("acpi: sci initialized (gsi=%d, vector=%d)\n",
                  Gsi, GAcpiSci.Vector);

    RETURN(SUCCESS);
}

UINT32 AcpiSciGetGsi(VOID) {
    return GAcpiSci.Gsi;
}
