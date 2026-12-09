#include <Drivers/Chipset/Piix3.h>
#include <Drivers/Chipset.h>
#include <Mem/Allocator.h>
#include <Drivers/Pci.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Io/StdErr.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SysDevice.h>
#include <KDriver.h>
#include <Return.h>
#include <Asm/Io.h>

/* ============================================================================
 * Global state
 * ========================================================================== */
typedef struct {
    BOOL        Present;
    BOOL        IsaDetected;
    BOOL        IdeDetected;
    BOOL        UsbDetected;
    BOOL        PmDetected;

    PciDevice  *IsaPci;
    PciDevice  *IdePci;
    PciDevice  *UsbPci;
    PciDevice  *PmPci;

    UINT16      PmBase;

    SysDevice  *IsaSysDev;
    SysDevice  *IdeSysDev;
    SysDevice  *UsbSysDev;
    SysDevice  *PmSysDev;

    KDriver    *Driver;
} Piix3State;

STATIC Piix3State GPiix3 = {0};

/* ============================================================================
 * PM I/O helpers
 * ========================================================================== */
STATIC UINT32 Piix3PmReadImpl(UINT16 Offset, UINT8 Width) {
    if (!GPiix3.PmDetected || GPiix3.PmBase == 0) return 0;
    UINT16 Port = GPiix3.PmBase + Offset;
    switch (Width) {
    case 1: return Inb(Port);
    case 2: return Inw(Port);
    case 4: return Inl(Port);
    }
    return 0;
}

STATIC VOID Piix3PmWriteImpl(UINT16 Offset, UINT32 Value, UINT8 Width) {
    if (!GPiix3.PmDetected || GPiix3.PmBase == 0) return;
    UINT16 Port = GPiix3.PmBase + Offset;
    switch (Width) {
    case 1: Outb(Port, (UINT8)Value); break;
    case 2: Outw(Port, (UINT16)Value); break;
    case 4: Outl(Port, Value); break;
    }
}

UINT16 Piix3GetPmBase(VOID) { return GPiix3.PmBase; }
BOOL Piix3IsPresent(VOID) { return GPiix3.Present; }
BOOL Piix3PmDetected(VOID) { return GPiix3.PmDetected; }
VOID Piix3PmWrite(UINT16 Offset, UINT32 Value, UINT8 Width) { Piix3PmWriteImpl(Offset, Value, Width); }
UINT32 Piix3PmRead(UINT16 Offset, UINT8 Width) { return Piix3PmReadImpl(Offset, Width); }

/* ============================================================================
 * Shutdown / Sleep
 * ========================================================================== */
STATIC VOID Piix3PmShutdownImpl(VOID) {
    if (!GPiix3.PmDetected) return;
    StdOutPrintf("piix3: shutting down via PM registers\n");
    Piix3PmWriteImpl(PIIX3_PM1A_STS, 0xFFFF, 2);
    UINT16 Cnt = (5 << PIIX3_PM1A_CNT_SLP_TYP_SHIFT) | PIIX3_PM1A_CNT_SLP_EN;
    Piix3PmWriteImpl(PIIX3_PM1A_CNT, Cnt, 2);
    StdErrPrintf("piix3: PM shutdown failed, falling back\n");
}

STATIC VOID Piix3PmSleepImpl(UINT8 SlpTyp) {
    if (!GPiix3.PmDetected) return;
    Piix3PmWriteImpl(PIIX3_PM1A_STS, 0xFFFF, 2);
    UINT16 Cnt = ((UINT16)(SlpTyp & 0x7) << PIIX3_PM1A_CNT_SLP_TYP_SHIFT) | PIIX3_PM1A_CNT_SLP_EN;
    Piix3PmWriteImpl(PIIX3_PM1A_CNT, Cnt, 2);
}

VOID Piix3Shutdown(VOID) { Piix3PmShutdownImpl(); }
VOID Piix3Sleep(UINT8 SlpTyp) { Piix3PmSleepImpl(SlpTyp); }

/* ============================================================================
 * PIRQ Routing
 * ========================================================================== */
STATIC INT Piix3PirqSetImpl(UINT8 PirqPin, UINT8 Irq) {
    if (!GPiix3.IsaDetected || !GPiix3.IsaPci) return NO_OBJECT;
    if (PirqPin > 3) return INCORRECT_VALUE;
    UINT8 Value = (Irq == 0) ? PIIX3_PIRQ_DISABLED : Irq;
    UINT32 Reg = PciRead(GPiix3.IsaPci, PIIX3_ISA_PIRQRC + PirqPin);
    Reg = (Reg & ~0xFF) | Value;
    PciWriteConfig(GPiix3.IsaPci, PIIX3_ISA_PIRQRC + PirqPin, Reg, 1);
    StdOutPrintf("piix3: PIRQ%u -> IRQ %s\n", PirqPin, Irq ? "routed" : "disabled");
    return SUCCESS;
}

STATIC INT Piix3PirqGetImpl(UINT8 PirqPin, UINT8 *OutIrq) {
    if (!GPiix3.IsaDetected || !GPiix3.IsaPci || !OutIrq) return NO_OBJECT;
    if (PirqPin > 3) return INCORRECT_VALUE;
    UINT8 Val = (UINT8)(PciRead(GPiix3.IsaPci, PIIX3_ISA_PIRQRC + PirqPin) & 0xFF);
    *OutIrq = (Val == PIIX3_PIRQ_DISABLED) ? 0 : Val;
    return SUCCESS;
}

INT Piix3SetPirqRoute(UINT8 PirqPin, UINT8 Irq) { return Piix3PirqSetImpl(PirqPin, Irq); }
INT Piix3GetPirqRoute(UINT8 PirqPin, UINT8 *OutIrq) { return Piix3PirqGetImpl(PirqPin, OutIrq); }

/* ============================================================================
 * PM Base Address Setup
 * ========================================================================== */
STATIC INT Piix3SetupPmBase(PciDevice *PmPci) {
    UINT32 Pmba = PciRead(PmPci, PIIX3_PM_PMBA);
    UINT16 Base = (UINT16)(Pmba & PIIX3_PMBA_MASK);

    if (Base == 0) {
        Base = PIIX3_PM_DEFAULT_BASE;
        Pmba = (Base & PIIX3_PMBA_MASK) | PIIX3_PMBA_EN;
        PciWrite(PmPci, PIIX3_PM_PMBA, Pmba);
        StdOutPrintf("piix3: PMBA was 0, set to 0x%X\n", Base);
    }

    Pmba = PciRead(PmPci, PIIX3_PM_PMBA);
    if (!(Pmba & PIIX3_PMBA_EN)) {
        Pmba |= PIIX3_PMBA_EN;
        PciWrite(PmPci, PIIX3_PM_PMBA, Pmba);
    }

    UINT16 Cmd = (UINT16)(PciRead(PmPci, 0x04) & 0xFFFF);
    Cmd |= PCI_CMD_IO_SPACE;
    PciWriteConfig(PmPci, 0x04, Cmd, 2);

    GPiix3.PmBase = Base;
    StdOutPrintf("piix3: PM I/O base = 0x%X\n", Base);

    UINT16 Sts = Inw(Base + PIIX3_PM1A_STS);
    if (Sts == 0xFFFF) {
        StdErrPrintf("piix3: PM registers not responding\n");
        return DEVICE_ERROR;
    }
    StdOutPrintf("piix3: PM1a_STS = 0x%04X (PM OK)\n", Sts);
    return SUCCESS;
}

STATIC INT Piix3PmInitImpl(VOID) {
    if (!GPiix3.PmDetected || !GPiix3.PmPci) return NOT_FOUND;
    return Piix3SetupPmBase(GPiix3.PmPci);
}

STATIC BOOL Piix3PmIsReadyImpl(VOID) {
    return GPiix3.PmDetected && GPiix3.PmBase != 0;
}

STATIC UINT16 Piix3PmGetBaseImpl(VOID) {
    return GPiix3.PmBase;
}

/* ============================================================================
 * IDE Timing Setup
 * ========================================================================== */
STATIC INT Piix3IdeSetTimingImpl(UINT8 Channel, UINT8 Mode) {
    if (!GPiix3.IdeDetected || !GPiix3.IdePci) return NO_OBJECT;
    if (Channel > 1) return INCORRECT_VALUE;
    UINT16 Offset = (Channel == 0) ? PIIX3_IDE_IDETIM0 : PIIX3_IDE_IDETIM1;
    UINT16 Tim = PciRead(GPiix3.IdePci, Offset) & 0xFFFF;
    switch (Mode) {
    case 0: Tim &= ~(PIIX3_IDETIM_FAST | PIIX3_IDETIM_IDE); break;
    case 1: case 2: Tim |= PIIX3_IDETIM_IDE | PIIX3_IDETIM_FAST; break;
    default: return NOT_SUPPORTED;
    }
    PciWriteConfig(GPiix3.IdePci, Offset, Tim, 2);
    StdOutPrintf("piix3: IDE ch%u timing set to mode %u\n", Channel, Mode);
    return SUCCESS;
}

STATIC INT Piix3IdeNativeModeImpl(VOID) {
    if (!GPiix3.IdeDetected || !GPiix3.IdePci) return NO_OBJECT;
    UINT8 ProgIf = (UINT8)((PciRead(GPiix3.IdePci, 0x08) >> 8) & 0xFF);
    ProgIf |= 0x05;
    PciWriteConfig(GPiix3.IdePci, 0x08,
                   (PciRead(GPiix3.IdePci, 0x08) & 0xFFFF00FF) | ((UINT32)ProgIf << 8), 4);
    return SUCCESS;
}

STATIC VOID Piix3SetupIdeTiming(PciDevice *IdePci) {
    UINT16 Tim0 = PciRead(IdePci, PIIX3_IDE_IDETIM0) & 0xFFFF;
    Tim0 |= PIIX3_IDETIM_IDE | PIIX3_IDETIM_FAST;
    PciWriteConfig(IdePci, PIIX3_IDE_IDETIM0, Tim0, 2);
    UINT16 Tim1 = PciRead(IdePci, PIIX3_IDE_IDETIM1) & 0xFFFF;
    Tim1 |= PIIX3_IDETIM_IDE | PIIX3_IDETIM_FAST;
    PciWriteConfig(IdePci, PIIX3_IDE_IDETIM1, Tim1, 2);
    StdOutPrintf("piix3: IDE timing configured (fast PIO)\n");
}

/* ============================================================================
 * USB Legacy Support
 * ========================================================================== */
STATIC INT Piix3UsbLegacyEnableImpl(VOID)  { return NOT_SUPPORTED; }
STATIC INT Piix3UsbLegacyDisableImpl(VOID) { return NOT_SUPPORTED; }

/* ============================================================================
 * Reset
 * ========================================================================== */
STATIC VOID Piix3ResetImpl(VOID) {
    Outb(0x64, 0xFE);
}

/* ============================================================================
 * ChipsetOps vtable
 * ========================================================================== */
CONST ChipsetOps Piix3Ops = {
    .Name              = "Intel PIIX3",
    .Kind              = CHIPSET_PIIX3,
    .Capabilities      = CHIPSET_CAP_PM | CHIPSET_CAP_PIRQ | CHIPSET_CAP_IDE_TIMING,
    .PmInit            = Piix3PmInitImpl,
    .PmIsReady         = Piix3PmIsReadyImpl,
    .PmGetBase         = Piix3PmGetBaseImpl,
    .PmRead            = Piix3PmReadImpl,
    .PmWrite           = Piix3PmWriteImpl,
    .PmShutdown        = Piix3PmShutdownImpl,
    .PmSleep           = Piix3PmSleepImpl,
    .PirqSetRoute      = Piix3PirqSetImpl,
    .PirqGetRoute      = Piix3PirqGetImpl,
    .IdeSetTiming      = Piix3IdeSetTimingImpl,
    .IdeSetNativeMode  = Piix3IdeNativeModeImpl,
    .UsbLegacyEnable   = Piix3UsbLegacyEnableImpl,
    .UsbLegacyDisable  = Piix3UsbLegacyDisableImpl,
    .UsbLegacyIsEnabled = NULLPTR,
    .SmbusInit         = NULLPTR,
    .SmbusReadByte     = NULLPTR,
    .SmbusWriteByte    = NULLPTR,
    .Reset             = Piix3ResetImpl,
};

/* ============================================================================
 * SysDevice Registration
 * ========================================================================== */
STATIC VOID Piix3RegisterSysDevices(VOID) {
    SysDevice *PciBus = PciGetSysDevice();
    if (!PciBus) PciBus = SysDeviceGetRoot();
    if (!PciBus) return;

    if (GPiix3.IsaDetected) {
        GPiix3.IsaSysDev = SysDeviceCreate(PciBus, "PIIX3-ISA", "Intel PIIX3 ISA Bridge", SYSDEV_TYPE_BUS);
        if (GPiix3.IsaSysDev) {
            SysDeviceSetPropU32(GPiix3.IsaSysDev, "vendor", PIIX3_VENDOR_INTEL);
            SysDeviceSetPropU32(GPiix3.IsaSysDev, "device", PIIX3_DEVID_ISA);
            SysDeviceSetPropU32(GPiix3.IsaSysDev, "function", 0);
            SysDeviceSetState(GPiix3.IsaSysDev, SYSDEV_STATE_ENABLED);
        }
    }

    if (GPiix3.IdeDetected) {
        GPiix3.IdeSysDev = SysDeviceCreate(PciBus, "PIIX3-IDE", "Intel PIIX3 IDE Controller", SYSDEV_TYPE_STORAGE);
        if (GPiix3.IdeSysDev) {
            SysDeviceSetPropU32(GPiix3.IdeSysDev, "vendor", PIIX3_VENDOR_INTEL);
            SysDeviceSetPropU32(GPiix3.IdeSysDev, "device", PIIX3_DEVID_IDE);
            SysDeviceSetPropU32(GPiix3.IdeSysDev, "function", 1);
            SysDeviceSetState(GPiix3.IdeSysDev, SYSDEV_STATE_ENABLED);
        }
    }

    if (GPiix3.UsbDetected) {
        GPiix3.UsbSysDev = SysDeviceCreate(PciBus, "PIIX3-USB", "Intel PIIX3 USB (OHCI)", SYSDEV_TYPE_SERIAL);
        if (GPiix3.UsbSysDev) {
            SysDeviceSetPropU32(GPiix3.UsbSysDev, "vendor", PIIX3_VENDOR_INTEL);
            SysDeviceSetPropU32(GPiix3.UsbSysDev, "device", PIIX3_DEVID_USB);
            SysDeviceSetPropU32(GPiix3.UsbSysDev, "function", 2);
            SysDeviceSetState(GPiix3.UsbSysDev, SYSDEV_STATE_ENABLED);
        }
    }

    if (GPiix3.PmDetected) {
        GPiix3.PmSysDev = SysDeviceCreate(PciBus, "PIIX3-PM", "Intel PIIX3 Power Management", SYSDEV_TYPE_POWER);
        if (GPiix3.PmSysDev) {
            SysDeviceSetPropU32(GPiix3.PmSysDev, "vendor", PIIX3_VENDOR_INTEL);
            SysDeviceSetPropU32(GPiix3.PmSysDev, "device", PIIX3_DEVID_PM);
            SysDeviceSetPropU32(GPiix3.PmSysDev, "function", 3);
            SysDeviceSetPropHex(GPiix3.PmSysDev, "pm_base", GPiix3.PmBase);
            SysDeviceSetState(GPiix3.PmSysDev, SYSDEV_STATE_ENABLED);
        }
    }
}

/* ============================================================================
 * PCI Probe
 * ========================================================================== */
STATIC VOID Piix3ProbeOne(PciDevice *Dev) {
    if (Dev->VendorId != PIIX3_VENDOR_INTEL) return;

    switch (Dev->DeviceId) {
    case PIIX3_DEVID_ISA:
        GPiix3.IsaDetected = TRUE;
        GPiix3.IsaPci = Dev;
        StdOutPrintf("piix3: ISA bridge found (fn %u)\n", Dev->Function);
        break;
    case PIIX3_DEVID_IDE:
        GPiix3.IdeDetected = TRUE;
        GPiix3.IdePci = Dev;
        StdOutPrintf("piix3: IDE controller found (fn %u)\n", Dev->Function);
        Piix3SetupIdeTiming(Dev);
        break;
    case PIIX3_DEVID_USB:
        GPiix3.UsbDetected = TRUE;
        GPiix3.UsbPci = Dev;
        StdOutPrintf("piix3: USB controller found (fn %u)\n", Dev->Function);
        break;
    case PIIX3_DEVID_PM:
        GPiix3.PmDetected = TRUE;
        GPiix3.PmPci = Dev;
        StdOutPrintf("piix3: PM controller found (fn %u)\n", Dev->Function);
        break;
    }
}

/* ============================================================================
 * Init
 * ========================================================================== */
INT Piix3Init(VOID) {
    if (GPiix3.Present) return ALREADY_EXISTS;
    MemSet(&GPiix3, 0, sizeof(GPiix3));

    PciDevice *IsaDev = NULLPTR;
    PciDevice *Dev = PciGetFirst();
    while (Dev) {
        if (Dev->VendorId == PIIX3_VENDOR_INTEL && Dev->DeviceId == PIIX3_DEVID_ISA) {
            IsaDev = Dev;
            break;
        }
        Dev = PciGetNext(Dev);
    }

    if (!IsaDev) {
        return NOT_FOUND;
    }

    StdOutPrintf("piix3: ISA bridge at %02X:%02X.%X, rescanning slot...\n",
                 IsaDev->Bus, IsaDev->Slot, IsaDev->Function);
    
    UINT8 HeaderType = (UINT8)((PciRead(IsaDev, 0x0C) >> 16) & 0xFF);
    BOOL IsMultifunc = (HeaderType & 0x80) != 0;
    
    if (!IsMultifunc) {
        StdOutPrintf("piix3: multifunction bit not set, forcing rescan...\n");
        for (UINT8 Func = 1; Func < 8; Func++) {
            UINT32 Vendor = PciLegacyRead(IsaDev->Segment, IsaDev->Bus, IsaDev->Slot, Func, 0) & 0xFFFF;
            if (Vendor == PCI_INVALID_VENDOR) continue;
            
            UINT32 Device = (PciLegacyRead(IsaDev->Segment, IsaDev->Bus, IsaDev->Slot, Func, 0) >> 16) & 0xFFFF;
            StdOutPrintf("piix3: found function %u: %04X:%04X\n", Func, Vendor, Device);
            
            PciDevice *NewDev = (PciDevice *)MemoryAllocate(sizeof(PciDevice));
            if (!NewDev) continue;
            MemSet(NewDev, 0, sizeof(PciDevice));
            NewDev->Segment = IsaDev->Segment;
            NewDev->Bus = IsaDev->Bus;
            NewDev->Slot = IsaDev->Slot;
            NewDev->Function = Func;
            NewDev->VendorId = Vendor;
            NewDev->DeviceId = Device;
            
            extern PciDevice *PciDevices;
            NewDev->Next = PciDevices;
            PciDevices = NewDev;
        }
    }

    Dev = PciGetFirst();
    while (Dev) {
        Piix3ProbeOne(Dev);
        Dev = PciGetNext(Dev);
    }

    if (!GPiix3.IsaDetected) {
        return NOT_FOUND;
    }

    GPiix3.Present = TRUE;

    if (GPiix3.PmDetected && GPiix3.PmPci) {
        INT Rc = Piix3SetupPmBase(GPiix3.PmPci);
        if (Rc != SUCCESS) {
            StdWarnPrintf("piix3: PM setup failed (%d)\n", Rc);
            GPiix3.PmDetected = FALSE;
        }
    }

    GPiix3.Driver = KDriverGenerateStruct("PIIX3", 0, TRUE, &GPiix3, NULLPTR);
    if (GPiix3.Driver) KDriverRegister(GPiix3.Driver);
 
    Piix3RegisterSysDevices();

    ChipsetRegisterOps(&Piix3Ops);

    StdOutPrintf("piix3: chipset detected - ISA=%s IDE=%s USB=%s PM=%s\n",
                 GPiix3.IsaDetected ? "yes" : "no",
                 GPiix3.IdeDetected ? "yes" : "no",
                 GPiix3.UsbDetected ? "yes" : "no",
                 GPiix3.PmDetected ? "yes" : "no");

    if (GPiix3.PmDetected) {
        StdOutPrintf("piix3: PM I/O at 0x%X..0x%X\n", GPiix3.PmBase, GPiix3.PmBase + 0x3F);
    }

    return SUCCESS;
}

/* ============================================================================
 * SysDevice getters
 * ========================================================================== */
SysDevice *Piix3GetIsaDevice(VOID) { return GPiix3.IsaSysDev; }
SysDevice *Piix3GetIdeDevice(VOID) { return GPiix3.IdeSysDev; }
SysDevice *Piix3GetUsbDevice(VOID) { return GPiix3.UsbSysDev; }
SysDevice *Piix3GetPmDevice(VOID)  { return GPiix3.PmSysDev; }