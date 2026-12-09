#include <Drivers/Acpi/Acpi.h>
#include <Mem/Allocator.h>
#include <Drivers/Pci.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <KDriver.h>
#include <Asm/Io.h>
#include <Return.h>
#include <Types.h>

/* ============================================================================
 * Globals
 * ========================================================================== */

PciDevice *PciDevices = NULLPTR;
STATIC UINT32 DeviceCount = 0;
STATIC SysDevice *GPciSysRoot = NULLPTR;

/* ECAM state — set by PciInitECAM() when MCFG is present. */
STATIC struct {
    BOOL    Present;
    UINT64  Base;       /* physical MMIO base */
    VOID   *Virt;       /* HHDM pointer */
    UINT8   StartBus;
    UINT8   EndBus;
} GEcam = {0};

/* ============================================================================
 * Config space — low level
 * ========================================================================== */

STATIC INLINE UINT32 PciLegacyMakeAddr(UINT16 Segment, UINT8 Bus, UINT8 Slot,
                                       UINT8 Func, UINT8 Offset) {
    return (1u << 31)
         | ((UINT32)Bus << 16)
         | ((UINT32)Slot << 11)
         | ((UINT32)Func << 8)
         | (Offset & 0xFC);
}

UINT32 PciLegacyRead(UINT16 Segment, UINT8 Bus, UINT8 Slot,
                            UINT8 Func, UINT8 Offset) {
    if (Segment != 0) return 0xFFFFFFFFu;    /* legacy can't do segment != 0 */
    Outl(PCI_CONFIG_ADDRESS, PciLegacyMakeAddr(Segment, Bus, Slot, Func, Offset));
    return Inl(PCI_CONFIG_DATA);
}

VOID PciLegacyWrite(UINT16 Segment, UINT8 Bus, UINT8 Slot,
                           UINT8 Func, UINT8 Offset, UINT32 Value) {
    if (Segment != 0) return;
    Outl(PCI_CONFIG_ADDRESS, PciLegacyMakeAddr(Segment, Bus, Slot, Func, Offset));
    Outl(PCI_CONFIG_DATA, Value);
}

/*
 * ECAM address. Per PCIe spec, each function gets 4 KB (256 * 16 bytes).
 * The MCFG entry provides (Segment, StartBus, EndBus, BaseAddress).
 */
STATIC VOID *PciEcamAddr(PciDevice *Dev, UINT16 Offset) {
    if (!GEcam.Present) return NULLPTR;
    if (Dev->Segment != 0) return NULLPTR;       /* MCFG covers only seg 0 here */
    if (Dev->Bus < GEcam.StartBus || Dev->Bus > GEcam.EndBus) return NULLPTR;
    if (Offset >= 0x1000) return NULLPTR;

    UINT64 Off = ((UINT64)(Dev->Bus - GEcam.StartBus) << 20)
               | ((UINT64)(Dev->Slot & 0x1F) << 15)
               | ((UINT64)(Dev->Function & 0x07) << 12)
               | (Offset & 0xFFC);
    return (VOID *)((UINT8 *)GEcam.Virt + Off);
}

/* Width-aware config access. Falls back to legacy 32-bit if ECAM is
 * missing, but only for offsets < 0x100. */
UINT32 PciReadConfig(PciDevice *Dev, UINT16 Offset, UINT8 Width) {
    if (!Dev) return 0xFFFFFFFFu;

    VOID *Ecam = PciEcamAddr(Dev, Offset);
    if (Ecam) {
        switch (Width) {
        case 1: return *(VOLATILE UINT8  *)Ecam;
        case 2: return *(VOLATILE UINT16 *)Ecam;
        default: return *(VOLATILE UINT32 *)Ecam;
        }
    }

    /* Legacy path — 32-bit only, offset < 0x100. */
    if (Offset >= 0x100) return 0xFFFFFFFFu;
    UINT32 V = PciLegacyRead(Dev->Segment, Dev->Bus, Dev->Slot,
                             Dev->Function, (UINT8)Offset);
    switch (Width) {
    case 1: return (V >> ((Offset & 3) * 8)) & 0xFF;
    case 2: return (V >> ((Offset & 2) * 8)) & 0xFFFF;
    default: return V;
    }
}

VOID PciWriteConfig(PciDevice *Dev, UINT16 Offset, UINT32 Value, UINT8 Width) {
    if (!Dev) return;

    VOID *Ecam = PciEcamAddr(Dev, Offset);
    if (Ecam) {
        switch (Width) {
        case 1: *(VOLATILE UINT8  *)Ecam = (UINT8)Value;  break;
        case 2: *(VOLATILE UINT16 *)Ecam = (UINT16)Value; break;
        default: *(VOLATILE UINT32 *)Ecam = Value;        break;
        }
        return;
    }

    if (Offset >= 0x100) return;
    UINT32 Old = PciLegacyRead(Dev->Segment, Dev->Bus, Dev->Slot,
                               Dev->Function, (UINT8)Offset);
    UINT32 Mask, Shift = (Offset & 3) * 8;
    switch (Width) {
    case 1: Mask = 0xFFu << Shift;        Value = (Value & 0xFF) << Shift;  break;
    case 2: Mask = 0xFFFFu << Shift;      Value = (Value & 0xFFFF) << Shift; break;
    default: Mask = 0xFFFFFFFFu;          break;
    }
    PciLegacyWrite(Dev->Segment, Dev->Bus, Dev->Slot,
                   Dev->Function, (UINT8)Offset, (Old & ~Mask) | Value);
}

UINT32 PciRead(PciDevice *Dev, UINT16 Offset) {
    return PciReadConfig(Dev, Offset, 4);
}

VOID PciWrite(PciDevice *Dev, UINT16 Offset, UINT32 Value) {
    PciWriteConfig(Dev, Offset, Value, 4);
}

STATIC UINT16 PciReadVendorRaw(UINT16 Segment, UINT8 Bus, UINT8 Slot, UINT8 Func) {
    UINT32 V = PciLegacyRead(Segment, Bus, Slot, Func, 0);
    /* If we have ECAM and the legacy bus returns 0xFFFF, try ECAM. */
    if ((V & 0xFFFF) == PCI_INVALID_VENDOR && GEcam.Present) {
        PciDevice Tmp = { .Segment = Segment, .Bus = Bus,
                          .Slot = Slot, .Function = Func };
        VOID *Ecam = PciEcamAddr(&Tmp, 0);
        if (Ecam) {
            V = *(VOLATILE UINT32 *)Ecam;
        }
    }
    return V & 0xFFFF;
}

/* ============================================================================
 * MCFG / ECAM setup
 * ========================================================================== */

STATIC VOID PciInitECAM(VOID) {
    SDTHeader *Raw = AcpiFindTable(ACPI_SIG_MCFG);
    if (!Raw) {
        StdOutPrintf("pci: no MCFG, using legacy 0xCF8/0xCFC\n");
        return;
    }

    MCFG *M = (MCFG *)Raw;
    UINT32 HdrLen = sizeof(MCFG);
    if (Raw->Length < HdrLen + sizeof(MCFGEntry)) {
        StdWarnPrintf("pci: MCFG too short\n");
        return;
    }

    MCFGEntry *E = (MCFGEntry *)((UINT8 *)Raw + HdrLen);
    /* Use the first entry. Multi-segment MCFG is rare and only appears
     * on large servers; we can extend later. */
    GEcam.Present  = TRUE;
    GEcam.Base     = E->BaseAddress;
    GEcam.StartBus = E->StartBus;
    GEcam.EndBus   = E->EndBus;

    /* The spec says MCFG base is always 256 MB-aligned (bits 0..27 = 0).
     * We map it as-is; the whole region is at most 256 MB, but almost
     * every machine exposes < 1 MB per segment. Map only [StartBus, EndBus]. */
    UINT64 Size = ((UINT64)(E->EndBus - E->StartBus + 1)) << 20;
    if (Size == 0 || Size > 0x10000000ULL) {
        StdWarnPrintf("pci: MCFG size looks wrong (%llu), disabling ECAM\n", Size);
        GEcam.Present = FALSE;
        return;
    }

    GEcam.Virt = (VOID *)PhysToVirt(GEcam.Base);
    StdOutPrintf("pci: ECAM base=0x%llX buses=%u..%u\n",
                 GEcam.Base, GEcam.StartBus, GEcam.EndBus);
}

/* ============================================================================
 * Capability walk
 * ========================================================================== */

UINT8 PciFindCap(PciDevice *Dev, UINT8 CapId) {
    if (!Dev) return 0;

    UINT16 Status = (UINT16)(PciRead(Dev, 0x04) >> 16);
    if (!(Status & (1 << 4))) return 0;

    UINT8 CapPtr = (UINT8)((PciRead(Dev, 0x34) >> 8) & 0xFC);
    if (CapPtr < 0x40 || CapPtr >= 0xFF) return 0;

    UINT8 Offset = CapPtr;
    /* Guard against broken firmware: cap list must terminate within
     * 48 hops (the entire 0x40..0xFF range, 4-byte granularity). */
    for (int Hop = 0; Hop < 48; Hop++) {
        if (Offset < 0x40 || Offset >= 0xFF) break;
        UINT8 Id = (UINT8)(PciRead(Dev, Offset) & 0xFF);
        if (Id == CapId) return Offset;
        UINT8 Next = (UINT8)((PciRead(Dev, Offset + 1) >> 8) & 0xFC);
        if (Next == Offset) break;   /* self-loop */
        if (Next < 0x40 || Next >= 0xFF) break;
        Offset = Next;
    }
    return 0;
}

UINT16 PciFindExtCap(PciDevice *Dev, UINT16 ExtCapId) {
    if (!Dev || !GEcam.Present) return 0;

    UINT16 Offset = 0x100;
    for (int Hop = 0; Hop < 64; Hop++) {
        UINT32 Hdr = PciReadConfig(Dev, Offset, 4);
        if (Hdr == 0 || Hdr == 0xFFFFFFFFu) return 0;
        UINT16 Id = (UINT16)(Hdr & 0xFFFF);
        if (Id == ExtCapId) return Offset;
        UINT16 Next = (UINT16)((Hdr >> 20) & 0xFFC);
        if (Next == Offset) break;
        if (Next < 0x100) break;
        Offset = Next;
    }
    return 0;
}

/* ============================================================================
 * PCIe detection
 * ========================================================================== */

STATIC VOID PciDetectPciE(PciDevice *Dev) {
    Dev->PciECapOffset = PciFindCap(Dev, PCI_CAP_ID_PCIe);
    if (!Dev->PciECapOffset) {
        Dev->IsPciE = FALSE;
        Dev->MsiCapOffset  = PciFindCap(Dev, PCI_CAP_ID_MSI);
        Dev->MsiXCapOffset = PciFindCap(Dev, PCI_CAP_ID_MSIX);
        return;
    }

    Dev->IsPciE = TRUE;

    UINT32 PciECap = PciRead(Dev, Dev->PciECapOffset);
    Dev->PciEVersion = (UINT8)((PciECap >> 16) & 0xF);
    Dev->PciEType    = (UINT8)((PciECap >> 20) & 0xF);

    UINT32 LinkCap = PciRead(Dev, Dev->PciECapOffset + 0x0C);
    Dev->MaxLinkSpeed = (UINT8)(LinkCap & 0xF);
    Dev->MaxLinkWidth = (UINT16)((LinkCap >> 4) & 0x3F);

    UINT32 LinkStatus = PciRead(Dev, Dev->PciECapOffset + 0x10);
    Dev->LinkSpeed = (UINT8)(LinkStatus & 0xF);
    Dev->LinkWidth = (UINT16)((LinkStatus >> 4) & 0x3F);

    Dev->MsiCapOffset  = PciFindCap(Dev, PCI_CAP_ID_MSI);
    Dev->MsiXCapOffset = PciFindCap(Dev, PCI_CAP_ID_MSIX);
}

/* ============================================================================
 * BAR detection
 * ========================================================================== */

STATIC VOID PciDetectBars(PciDevice *Dev) {
    UINT16 SavedCmd = Dev->Command;
    PciWriteConfig(Dev, 0x04, (UINT32)SavedCmd & ~0x07u, 2);

    for (INT I = 0; I < 6; I++) {
        UINT8 Offset = (UINT8)(0x10 + I * 4);
        UINT32 Bar = PciRead(Dev, Offset);

        if (Bar == 0) {
            Dev->Bars[I]     = 0;
            Dev->BarSizes[I] = 0;
            Dev->BarTypes[I] = 0;
            continue;
        }

        if (Bar & 0x01) {
            /* I/O space BAR */
            Dev->BarTypes[I] = 2;
            PciWrite(Dev, Offset, 0xFFFFFFFFu);
            UINT32 Size = PciRead(Dev, Offset);
            PciWrite(Dev, Offset, Bar);
            Size &= 0xFFFFFFFCu;
            if (Size == 0) Size = 0xFFFFFFFCu;
            Dev->Bars[I]     = Bar & 0xFFFFFFFCu;
            Dev->BarSizes[I] = (UINT64)(~Size + 1);
        } else {
            UINT8 Type = (UINT8)((Bar >> 1) & 0x03);
            if (Type == 0x00) {
                Dev->BarTypes[I] = 0;
                PciWrite(Dev, Offset, 0xFFFFFFFFu);
                UINT32 Size = PciRead(Dev, Offset);
                PciWrite(Dev, Offset, Bar);
                Size &= 0xFFFFFFF0u;
                if (Size == 0) Size = 0xFFFFFFF0u;
                Dev->Bars[I]     = Bar & 0xFFFFFFF0u;
                Dev->BarSizes[I] = (UINT64)(~Size + 1);
            } else if (Type == 0x02 && I < 5) {
                /* 64-bit memory BAR */
                Dev->BarTypes[I] = 1;
                UINT32 BarHigh = PciRead(Dev, Offset + 4);
                UINT64 FullBar = ((UINT64)BarHigh << 32) | (Bar & 0xFFFFFFF0u);

                PciWrite(Dev, Offset,     0xFFFFFFFFu);
                PciWrite(Dev, Offset + 4, 0xFFFFFFFFu);

                UINT32 SizeLo = PciRead(Dev, Offset);
                UINT32 SizeHi = PciRead(Dev, Offset + 4);

                PciWrite(Dev, Offset,     Bar);
                PciWrite(Dev, Offset + 4, BarHigh);

                UINT64 FullMask = ((UINT64)SizeHi << 32) | (SizeLo & 0xFFFFFFF0u);
                Dev->Bars[I]     = FullBar;
                Dev->BarSizes[I] = (FullMask == 0) ? 0 : (~FullMask + 1);

                /* Mark the upper BAR as consumed. */
                Dev->BarTypes[I + 1] = 0xFF;
                I++;
            } else {
                Dev->BarTypes[I] = 0xFF;
            }
        }
    }

    PciWriteConfig(Dev, 0x04, SavedCmd, 2);
}

/* ============================================================================
 * Probe / scan
 * ========================================================================== */

PciDevice *PciProbe(UINT16 Segment, UINT8 Bus, UINT8 Slot, UINT8 Func) {
    UINT16 Vendor = PciReadVendorRaw(Segment, Bus, Slot, Func);
    if (Vendor == PCI_INVALID_VENDOR) return NULLPTR;

    PciDevice *Dev = (PciDevice *)MemoryAllocate(sizeof(PciDevice));
    if (!Dev) return NULLPTR;
    MemSet(Dev, 0, sizeof(PciDevice));

    Dev->Segment  = Segment;
    Dev->Bus      = Bus;
    Dev->Slot     = Slot;
    Dev->Function = Func;

    UINT32 Reg00 = PciRead(Dev, 0x00);
    Dev->VendorId = Vendor;
    Dev->DeviceId = (UINT16)(Reg00 >> 16);

    UINT32 Reg04 = PciRead(Dev, 0x04);
    Dev->Command = (UINT16)(Reg04 & 0xFFFF);
    Dev->Status  = (UINT16)(Reg04 >> 16);

    UINT32 Reg08 = PciRead(Dev, 0x08);
    Dev->RevisionId = (UINT8)(Reg08 & 0xFF);
    Dev->ProgIf     = (UINT8)((Reg08 >> 8) & 0xFF);
    Dev->SubClass   = (UINT8)((Reg08 >> 16) & 0xFF);
    Dev->ClassCode  = (UINT8)((Reg08 >> 24) & 0xFF);

    UINT32 Reg0C = PciRead(Dev, 0x0C);
    Dev->CacheLine   = (UINT8)(Reg0C & 0xFF);
    Dev->LatencyTimer= (UINT8)((Reg0C >> 8) & 0xFF);
    Dev->HeaderType  = (UINT8)((Reg0C >> 16) & 0xFF);
    Dev->Bist        = (UINT8)((Reg0C >> 24) & 0xFF);

    UINT32 Reg3C = PciRead(Dev, 0x3C);
    Dev->InterruptLine = (UINT8)(Reg3C & 0xFF);
    Dev->InterruptPin  = (UINT8)((Reg3C >> 8) & 0xFF);

    /* Bridge ranges. */
    if ((Dev->HeaderType & 0x7F) == PCI_HEADER_TYPE_BRIDGE) {
        UINT32 BusReg = PciRead(Dev, 0x18);
        Dev->PrimaryBus     = (UINT8)(BusReg & 0xFF);
        Dev->SecondaryBus   = (UINT8)((BusReg >> 8) & 0xFF);
        Dev->SubordinateBus = (UINT8)((BusReg >> 16) & 0xFF);
    }

    PciDetectBars(Dev);
    PciDetectPciE(Dev);

    Dev->Next = PciDevices;
    PciDevices = Dev;
    DeviceCount++;

    return Dev;
}

STATIC VOID PciScanBus(UINT16 Segment, UINT8 Bus);

STATIC VOID PciScanFunction(UINT16 Segment, UINT8 Bus, UINT8 Slot, UINT8 Func) {
    PciDevice *Dev = PciProbe(Segment, Bus, Slot, Func);
    if (!Dev) return;

    /* PCI-to-PCI bridge: scan secondary bus. */
    if ((Dev->HeaderType & 0x7F) == PCI_HEADER_TYPE_BRIDGE) {
        if (Dev->SecondaryBus != 0 && Dev->SecondaryBus != Bus) {
            PciScanBus(Segment, Dev->SecondaryBus);
        }
    }
}

STATIC VOID PciScanDevice(UINT16 Segment, UINT8 Bus, UINT8 Slot) {
    if (PciReadVendorRaw(Segment, Bus, Slot, 0) == PCI_INVALID_VENDOR) return;

    PciDevice *First = PciProbe(Segment, Bus, Slot, 0);
    if (!First) return;

    if (First->HeaderType & PCI_HEADER_TYPE_MULTIFUNC) {
        for (UINT8 Func = 1; Func < 8; Func++) {
            PciDevice *Dev = PciProbe(Segment, Bus, Slot, Func);
            if (!Dev) continue;
            if ((Dev->HeaderType & 0x7F) == PCI_HEADER_TYPE_BRIDGE &&
                Dev->SecondaryBus != 0 && Dev->SecondaryBus != Bus) {
                PciScanBus(Segment, Dev->SecondaryBus);
            }
        }
    }
}

STATIC VOID PciScanBus(UINT16 Segment, UINT8 Bus) {
    for (UINT8 Slot = 0; Slot < 32; Slot++) {
        PciScanDevice(Segment, Bus, Slot);
    }
}

/* ============================================================================
 * Public init / scan
 * ========================================================================== */

VOID PciInit(VOID) {
    PciInitECAM();

    /*
     * Try buses 0..255 (and segment 0) like Linux does on the
     * "pci=conf1" path. Only really long on servers with many
     * root ports; on a typical VM it stops early because
     * PciScanBus(0) already covers everything.
     */
    PciScanBus(0, 0);

    KDriverRegister(KDriverGenerateStruct("PCI", DCL0, TRUE, NULLPTR, NULLPTR));

    PciRegisterSysDevices();

    StdOutPrintf("pci: %u device(s), ECAM=%s\n",
                 DeviceCount, GEcam.Present ? "on" : "off");
}

STATIC VOID PciFreeAll(VOID) {
    PciDevice *Dev = PciDevices;
    while (Dev) {
        PciDevice *Next = Dev->Next;
        MemoryFree(Dev);
        Dev = Next;
    }
    PciDevices = NULLPTR;
    DeviceCount = 0;
}

INT PciScan(VOID) {
    PciFreeAll();
    PciInit();
    return (INT)DeviceCount;
}

/*
 * Rescan: keep existing PciDevice objects, add only new ones.
 * Needed for hot-plug (e.g. USB device attached after boot).
 */
INT PciRescan(VOID) {
    /* Snapshot existing (Bus,Slot,Func). Then scan and add new. */
    PciDevice *NewList = NULLPTR;
    UINT32 NewCount = 0;

    /* Walk all (Bus,Slot,Func) and probe only those we don't have. */
    for (UINT32 Slot = 0; Slot < 32; Slot++) {
        if (PciReadVendorRaw(0, 0, (UINT8)Slot, 0) == PCI_INVALID_VENDOR) continue;

        for (UINT8 Func = 0; Func < 8; Func++) {
            if (PciReadVendorRaw(0, 0, (UINT8)Slot, Func) == PCI_INVALID_VENDOR) {
                if (Func == 0) break;
                continue;
            }

            BOOL Found = FALSE;
            for (PciDevice *D = PciDevices; D; D = D->Next) {
                if (D->Segment == 0 && D->Bus == 0 &&
                    D->Slot == (UINT8)Slot && D->Function == Func) {
                    Found = TRUE;
                    break;
                }
            }
            if (Found) continue;

            PciDevice *Dev = PciProbe(0, 0, (UINT8)Slot, Func);
            if (Dev) {
                Dev->Next = NewList;
                NewList = Dev;
                NewCount++;
            }
        }
    }

    if (NewCount > 0) {
        StdOutPrintf("pci: rescan found %u new device(s)\n", NewCount);
        PciRegisterSysDevices();
    }
    return (INT)NewCount;
}

/* ============================================================================
 * Find
 * ========================================================================== */

PciDevice *PciFind(UINT16 VendorId, UINT16 DeviceId) {
    for (PciDevice *D = PciDevices; D; D = D->Next) {
        if (D->VendorId == VendorId && D->DeviceId == DeviceId) return D;
    }
    return NULLPTR;
}

PciDevice *PciFindClass(UINT8 ClassCode, UINT8 SubClass) {
    for (PciDevice *D = PciDevices; D; D = D->Next) {
        if (D->ClassCode == ClassCode && D->SubClass == SubClass) return D;
    }
    return NULLPTR;
}

PciDevice *PciFindBySegmentBusDevFunc(UINT16 Segment, UINT8 Bus,
                                       UINT8 Slot, UINT8 Func) {
    for (PciDevice *D = PciDevices; D; D = D->Next) {
        if (D->Segment == Segment && D->Bus == Bus &&
            D->Slot == Slot && D->Function == Func) return D;
    }
    return NULLPTR;
}

/* ============================================================================
 * Command register
 * ========================================================================== */

STATIC VOID PciCmdUpdate(PciDevice *Dev, UINT16 Set, UINT16 Clear) {
    UINT32 Reg = PciRead(Dev, 0x04);
    UINT16 Cmd = (UINT16)(Reg & 0xFFFF);
    Cmd |= Set;
    Cmd &= (UINT16)~Clear;
    /* Preserve Status in the upper 16 bits (write-1-to-clear). */
    Reg = (Reg & 0xFFFF0000u) | Cmd;
    PciWrite(Dev, 0x04, Reg);
    Dev->Command = Cmd;
}

VOID PciEnableIoSpace(PciDevice *Dev)      { PciCmdUpdate(Dev, PCI_CMD_IO_SPACE, 0); }
VOID PciEnableMemorySpace(PciDevice *Dev)  { PciCmdUpdate(Dev, PCI_CMD_MEM_SPACE, 0); }
VOID PciEnableBusmaster(PciDevice *Dev)    { PciCmdUpdate(Dev, PCI_CMD_BUS_MASTER, 0); }
VOID PciDisableBusmaster(PciDevice *Dev)   { PciCmdUpdate(Dev, 0, PCI_CMD_BUS_MASTER); }
VOID PciDisableIntx(PciDevice *Dev)        { PciCmdUpdate(Dev, PCI_CMD_INTX_DISABLE, 0); }
VOID PciEnableIntx(PciDevice *Dev)         { PciCmdUpdate(Dev, 0, PCI_CMD_INTX_DISABLE); }

VOID PciEnable(PciDevice *Dev) {
    PciCmdUpdate(Dev, PCI_CMD_IO_SPACE | PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER, 0);
}

/* ============================================================================
 * MSI (legacy, single vector)
 * ========================================================================== */

INT PciEnableMsi(PciDevice *Dev, UINT8 Vector, UINT32 ApicId) {
    if (!Dev) return NO_OBJECT;

    /* MSI address for xAPIC: 0xFEE00000 | (ApicId << 12).
     * MSI does not support x2APIC IDs > 255. */
    if (ApicId > 0xFF) {
        StdErrPrintf("pci: MSI cannot address x2APIC id %u\n", ApicId);
        return NOT_SUPPORTED;
    }

    UINT8 Offset = PciFindCap(Dev, PCI_CAP_ID_MSI);
    if (!Offset) return NO_OBJECT;

    UINT16 MsgControl = (UINT16)(PciRead(Dev, Offset + 2) & 0xFFFF);
    BOOL Is64Bit        = (MsgControl & PCI_MSI_FLAGS_64BIT)    != 0;
    BOOL PerVectorMask  = (MsgControl & PCI_MSI_FLAGS_MASKABLE) != 0;

    UINT8 AddrOffset = (UINT8)(Offset + 4);
    UINT8 DataOffset = Is64Bit ? (UINT8)(Offset + 12) : (UINT8)(Offset + 8);
    UINT8 MaskOffset = PerVectorMask
                     ? (Is64Bit ? (UINT8)(Offset + 16) : (UINT8)(Offset + 12))
                     : 0;

    UINT32 MsiAddr = PCI_MSI_ADDRESS_APIC_BASE | ((ApicId & 0xFF) << 12);
    PciWrite(Dev, AddrOffset, MsiAddr);
    if (Is64Bit) PciWrite(Dev, AddrOffset + 4, 0);

    /* Data is 16-bit. */
    PciWriteConfig(Dev, DataOffset, Vector, 2);

    if (PerVectorMask && MaskOffset) {
        PciWrite(Dev, MaskOffset, 0);   /* unmask all */
    }

    MsgControl |= PCI_MSI_FLAGS_ENABLE;
    PciWriteConfig(Dev, Offset + 2, MsgControl, 2);

    /* Disable legacy INTx so we don't get two interrupts. */
    PciDisableIntx(Dev);
    Dev->InterruptLine = 0xFF;

    Dev->MsiCapOffset = Offset;
    Dev->MsiEnabled = TRUE;
    return SUCCESS;
}

VOID PciDisableMsi(PciDevice *Dev) {
    if (!Dev || !Dev->MsiCapOffset) return;
    UINT16 MsgControl = (UINT16)(PciRead(Dev, Dev->MsiCapOffset + 2) & 0xFFFF);
    MsgControl &= (UINT16)~PCI_MSI_FLAGS_ENABLE;
    PciWriteConfig(Dev, Dev->MsiCapOffset + 2, MsgControl, 2);
    Dev->MsiEnabled = FALSE;
}

/* ============================================================================
 * MSI-X (full implementation)
 * ========================================================================== */

STATIC PciMsiXTableEntry *PciMsiXTable(PciDevice *Dev) {
    if (!Dev || !Dev->MsiXCapOffset) return NULLPTR;

    UINT32 TableOffset = PciRead(Dev, Dev->MsiXCapOffset + 4);
    UINT8  BarIdx = (UINT8)(TableOffset & 0x07);
    UINT32 Offset = TableOffset & ~0x07u;

    if (Dev->Bars[BarIdx] == 0) return NULLPTR;
    if (Dev->BarTypes[BarIdx] == 2) return NULLPTR;   /* I/O BAR — not allowed */

    /* Map the whole BAR (phys to HHDM). */
    UINT64 BarPhys = Dev->Bars[BarIdx] & 0xFFFFFFFFFFFFFFF0ull;
    VOID *BarVirt = (VOID *)PhysToVirt(BarPhys);
    return (PciMsiXTableEntry *)((UINT8 *)BarVirt + Offset);
}

VOID *PciMsiXVectorPba(PciDevice *Dev) {
    if (!Dev || !Dev->MsiXCapOffset) return NULLPTR;
    UINT32 PbaOffset = PciRead(Dev, Dev->MsiXCapOffset + 8);
    UINT8  BarIdx = (UINT8)(PbaOffset & 0x07);
    UINT32 Offset = PbaOffset & ~0x07u;
    if (Dev->Bars[BarIdx] == 0 || Dev->BarTypes[BarIdx] == 2) return NULLPTR;
    UINT64 BarPhys = Dev->Bars[BarIdx] & 0xFFFFFFFFFFFFFFF0ull;
    return (VOID *)((UINT8 *)PhysToVirt(BarPhys) + Offset);
}

INT PciEnableMsiX(PciDevice *Dev, INT NumVectors, UINT8 VectorBase,
                  UINT32 ApicId) {
    if (!Dev) return NO_OBJECT;
    if (ApicId > 0xFF) {
        StdErrPrintf("pci: MSI-X cannot address x2APIC id %u without IOMMU IR\n",
                     ApicId);
        return NOT_SUPPORTED;
    }

    UINT8 Offset = PciFindCap(Dev, PCI_CAP_ID_MSIX);
    if (!Offset) return NO_OBJECT;

    UINT16 MsgControl = (UINT16)(PciRead(Dev, Offset + 2) & 0xFFFF);
    INT TableSize = (INT)(MsgControl & PCI_MSIX_FLAGS_TABLE_SIZE) + 1;
    if (NumVectors <= 0 || NumVectors > TableSize) NumVectors = TableSize;

    /* Mask all first. */
    MsgControl |= PCI_MSIX_FLAGS_MASKALL;
    PciWriteConfig(Dev, Offset + 2, MsgControl, 2);

    PciMsiXTableEntry *Table = PciMsiXTable(Dev);
    if (!Table) {
        StdErrPrintf("pci: MSI-X table BAR not mapped\n");
        return DEVICE_ERROR;
    }

    UINT32 MsiAddr = PCI_MSI_ADDRESS_APIC_BASE | ((ApicId & 0xFF) << 12);

    /* Clear everything, then program the first NumVectors entries. */
    for (INT I = 0; I < TableSize; I++) {
        Table[I].AddrLo = 0;
        Table[I].AddrHi = 0;
        Table[I].Data   = 0;
        Table[I].VectorControl = 1;     /* masked */
    }

    for (INT I = 0; I < NumVectors; I++) {
        Table[I].AddrLo = MsiAddr;
        Table[I].AddrHi = 0;
        Table[I].Data   = (UINT32)(VectorBase + I);
        Table[I].VectorControl = 0;     /* unmasked */
    }

    /* Enable MSI-X, unmask everything. */
    MsgControl &= (UINT16)~PCI_MSIX_FLAGS_MASKALL;
    MsgControl |= PCI_MSIX_FLAGS_ENABLE;
    PciWriteConfig(Dev, Offset + 2, MsgControl, 2);

    PciDisableIntx(Dev);
    Dev->InterruptLine = 0xFF;

    Dev->MsiXCapOffset = Offset;
    Dev->MsiXTableSize = (UINT16)TableSize;
    Dev->MsiXEnabled   = TRUE;
    return SUCCESS;
}

VOID PciDisableMsiX(PciDevice *Dev) {
    if (!Dev || !Dev->MsiXCapOffset) return;
    UINT16 MsgControl = (UINT16)(PciRead(Dev, Dev->MsiXCapOffset + 2) & 0xFFFF);
    MsgControl &= (UINT16)~PCI_MSIX_FLAGS_ENABLE;
    PciWriteConfig(Dev, Dev->MsiXCapOffset + 2, MsgControl, 2);
    Dev->MsiXEnabled = FALSE;
}

INT PciMsiXMask(PciDevice *Dev, UINT32 Index) {
    PciMsiXTableEntry *Table = PciMsiXTable(Dev);
    if (!Table || Index >= Dev->MsiXTableSize) return INCORRECT_VALUE;
    Table[Index].VectorControl |= 1;
    return SUCCESS;
}

INT PciMsiXUnmask(PciDevice *Dev, UINT32 Index) {
    PciMsiXTableEntry *Table = PciMsiXTable(Dev);
    if (!Table || Index >= Dev->MsiXTableSize) return INCORRECT_VALUE;
    Table[Index].VectorControl &= ~1u;
    return SUCCESS;
}

INT PciMsiXMaskAll(PciDevice *Dev) {
    if (!Dev || !Dev->MsiXCapOffset) return NO_OBJECT;
    UINT16 MsgControl = (UINT16)(PciRead(Dev, Dev->MsiXCapOffset + 2) & 0xFFFF);
    MsgControl |= PCI_MSIX_FLAGS_MASKALL;
    PciWriteConfig(Dev, Dev->MsiXCapOffset + 2, MsgControl, 2);
    return SUCCESS;
}

INT PciMsiXUnmaskAll(PciDevice *Dev) {
    if (!Dev || !Dev->MsiXCapOffset) return NO_OBJECT;
    UINT16 MsgControl = (UINT16)(PciRead(Dev, Dev->MsiXCapOffset + 2) & 0xFFFF);
    MsgControl &= (UINT16)~PCI_MSIX_FLAGS_MASKALL;
    PciWriteConfig(Dev, Dev->MsiXCapOffset + 2, MsgControl, 2);
    return SUCCESS;
}

/* ============================================================================
 * Enumeration
 * ========================================================================== */

PciDevice *PciGetFirst(VOID)         { return PciDevices; }
PciDevice *PciGetNext(PciDevice *D)  { return D ? D->Next : NULLPTR; }
UINT32     PciGetCount(VOID)         { return DeviceCount; }

BOOL PciEIsActive(PciDevice *Dev) { return Dev && Dev->IsPciE; }

CONST CHAR *PciETypeName(PciDevice *Dev) {
    if (!Dev || !Dev->IsPciE) return "PCI";
    switch (Dev->PciEType) {
    case 0x0: return "Endpoint";
    case 0x1: return "Legacy Endpoint";
    case 0x4: return "Root Port";
    case 0x5: return "Upstream Port";
    case 0x6: return "Downstream Port";
    case 0x7: return "PCIe-to-PCI Bridge";
    case 0x8: return "PCI-to-PCIe Bridge";
    default:  return "Unknown";
    }
}

UINT8 PciEGetSpeed(PciDevice *Dev) {
    return (Dev && Dev->IsPciE) ? Dev->LinkSpeed : 0;
}
UINT16 PciEGetWidth(PciDevice *Dev) {
    return (Dev && Dev->IsPciE) ? Dev->LinkWidth : 0;
}

/* ============================================================================
 * Vendor / class names
 * ========================================================================== */

CONST CHAR *PciVendorName(UINT16 VendorId) {
    switch (VendorId) {
    case 0x8086: return "Intel";
    case 0x1022: return "AMD";
    case 0x10DE: return "NVIDIA";
    case 0x10EC: return "Realtek";
    case 0x1002: return "ATI/AMD";
    case 0x1AF4: return "Red Hat (virtio)";
    case 0x1B36: return "Red Hat (QXL)";
    case 0x1234: return "QEMU";
    case 0x1AB8: return "Parallels";
    case 0x15AD: return "VMware";
    case 0x80EE: return "VirtualBox";
    case 0x14E4: return "Broadcom";
    case 0x11AB: return "Marvell";
    case 0x1B21: return "ASMedia";
    case 0x1106: return "VIA";
    case 0x197B: return "JMicron";
    case 0x1039: return "SiS";
    case 0x1043: return "ASUSTeK";
    case 0x104D: return "Sony";
    case 0x10DF: return "Emulex";
    case 0x1077: return "QLogic";
    case 0x15B3: return "Mellanox";
    case 0x0E11: return "Compaq";
    case 0x1011: return "DEC";
    case 0x1014: return "IBM";
    case 0x1028: return "Dell";
    case 0x103C: return "HP";
    case 0x1179: return "Toshiba";
    case 0x17AA: return "Lenovo";
    case 0x106B: return "Apple";
    default:     return "Unknown";
    }
}

CONST CHAR *PciClassName(UINT8 ClassCode, UINT8 SubClass) {
    switch (ClassCode) {
    case PCI_CLASS_STORAGE:
        switch (SubClass) {
        case 0x00: return "SCSI Controller";
        case 0x01: return "IDE Controller";
        case 0x04: return "Floppy Controller";
        case 0x05: return "IPI Bus Controller";
        case 0x06: return "SATA Controller";
        case 0x07: return "SAS Controller";
        case 0x08: return "NVM Controller";
        default:   return "Storage Controller";
        }
    case PCI_CLASS_NETWORK:
        switch (SubClass) {
        case 0x00: return "Ethernet Controller";
        case 0x01: return "Token Ring";
        case 0x02: return "FDDI";
        case 0x03: return "ATM";
        case 0x80: return "Network (other)";
        default:   return "Network Controller";
        }
    case PCI_CLASS_DISPLAY:
        switch (SubClass) {
        case 0x00: return "VGA Controller";
        case 0x01: return "XGA Controller";
        case 0x02: return "3D Controller";
        default:   return "Display Controller";
        }
    case PCI_CLASS_MULTIMEDIA:
        switch (SubClass) {
        case 0x00: return "Video Controller";
        case 0x01: return "Audio Controller";
        case 0x03: return "Audio Device";
        default:   return "Multimedia Device";
        }
    case PCI_CLASS_BRIDGE:
        switch (SubClass) {
        case 0x00: return "Host Bridge";
        case 0x01: return "ISA Bridge";
        case 0x02: return "EISA Bridge";
        case 0x03: return "MCA Bridge";
        case 0x04: return "PCI-to-PCI Bridge";
        case 0x05: return "PCMCIA Bridge";
        case 0x06: return "NuBus Bridge";
        case 0x07: return "CardBus Bridge";
        case 0x08: return "RACEway Bridge";
        case 0x80: return "Bridge (other)";
        default:   return "Bridge";
        }
    case PCI_CLASS_COMM:
        switch (SubClass) {
        case 0x00: return "Serial Controller";
        case 0x01: return "Parallel Controller";
        case 0x02: return "Multiport Serial";
        case 0x03: return "Modem";
        default:   return "Communication Controller";
        }
    case PCI_CLASS_SERIAL:
        switch (SubClass) {
        case 0x00: return "FireWire";
        case 0x01: return "ACCESS Bus";
        case 0x02: return "SSA";
        case 0x03: return "USB Controller";
        case 0x04: return "Fibre Channel";
        case 0x05: return "SMBus";
        case 0x06: return "InfiniBand";
        default:   return "Serial Bus Controller";
        }
    case PCI_CLASS_INPUT:
        switch (SubClass) {
        case 0x00: return "Keyboard Controller";
        case 0x01: return "Digitizer";
        case 0x02: return "Mouse Controller";
        case 0x03: return "Scanner";
        case 0x04: return "Gameport";
        default:   return "Input Device";
        }
    case PCI_CLASS_PROCESSOR:
        switch (SubClass) {
        case 0x00: return "386";
        case 0x01: return "486";
        case 0x02: return "Pentium";
        case 0x10: return "Alpha";
        case 0x20: return "PowerPC";
        case 0x40: return "Co-processor";
        default:   return "Processor";
        }
    default:
        return "Unknown Device";
    }
}

/* ============================================================================
 * SysDevice registration
 * ========================================================================== */

SysDevice *PciGetSysDevice(VOID) {
    return GPciSysRoot;
}

STATIC VOID PciMakeSysName(PciDevice *Dev, CHAR *Out, USIZE OutSize) {
    if (Dev->Segment == 0) {
        SnPrintf(Out, OutSize, "PCI/%02X:%02X.%X",
                 Dev->Bus, Dev->Slot, Dev->Function);
    } else {
        SnPrintf(Out, OutSize, "PCI/%04X:%02X:%02X.%X",
                 Dev->Segment, Dev->Bus, Dev->Slot, Dev->Function);
    }
}

STATIC VOID PciMakeSysDesc(PciDevice *Dev, CHAR *Out, USIZE OutSize) {
    SnPrintf(Out, OutSize, "%s %s",
             PciVendorName(Dev->VendorId),
             PciClassName(Dev->ClassCode, Dev->SubClass));
}

STATIC VOID PciAddBarResources(SysDevice *Sd, PciDevice *Dev) {
    for (INT I = 0; I < 6; I++) {
        if (Dev->BarTypes[I] == 0xFF) continue;   /* consumed */
        if (Dev->Bars[I] == 0 || Dev->BarSizes[I] == 0) continue;

        SysDeviceResType ResType =
            (Dev->BarTypes[I] == 2) ? SYSDEV_RES_IO : SYSDEV_RES_MMIO;

        SysDeviceAddResource(Sd, ResType, Dev->Bars[I], Dev->BarSizes[I]);

        CHAR Key[24];
        SnPrintf(Key, sizeof(Key), "bar%d", I);
        SysDeviceSetPropHex(Sd, Key, Dev->Bars[I]);

        SnPrintf(Key, sizeof(Key), "bar%d_size", I);
        SysDeviceSetPropHex(Sd, Key, Dev->BarSizes[I]);

        SnPrintf(Key, sizeof(Key), "bar%d_type", I);
        CONST CHAR *TypeStr =
            (Dev->BarTypes[I] == 2) ? "io" :
            (Dev->BarTypes[I] == 1) ? "mmio64" : "mmio32";
        SysDeviceSetProp(Sd, Key, TypeStr);
    }
}

STATIC VOID PciRegisterOne(PciDevice *Dev) {
    if (!Dev || !GPciSysRoot) return;

    CHAR Name[SYSDEV_NAME_MAX];
    CHAR Desc[SYSDEV_NAME_MAX];
    PciMakeSysName(Dev, Name, sizeof(Name));
    PciMakeSysDesc(Dev, Desc, sizeof(Desc));

    SysDevice *Sd = SysDeviceCreate(GPciSysRoot, Name, Desc,
                                     SYSDEV_TYPE_UNKNOWN);
    if (!Sd) return;

    SysDeviceSetPropHex(Sd, "vendor", Dev->VendorId);
    SysDeviceSetPropHex(Sd, "device", Dev->DeviceId);
    SysDeviceSetPropHex(Sd, "revision", Dev->RevisionId);
    SysDeviceSetPropHex(Sd, "class",
                        ((UINT32)Dev->ClassCode << 8) | Dev->SubClass);
    SysDeviceSetPropHex(Sd, "prog_if", Dev->ProgIf);
    SysDeviceSetProp(Sd, "vendor_name", PciVendorName(Dev->VendorId));
    SysDeviceSetProp(Sd, "class_name",
                     PciClassName(Dev->ClassCode, Dev->SubClass));

    SysDeviceSetPropU32(Sd, "segment", Dev->Segment);
    SysDeviceSetPropU32(Sd, "bus", Dev->Bus);
    SysDeviceSetPropU32(Sd, "slot", Dev->Slot);
    SysDeviceSetPropU32(Sd, "func", Dev->Function);

    if (Dev->InterruptPin != 0 &&
        Dev->InterruptLine != 0 && Dev->InterruptLine != 0xFF) {
        SysDeviceAddResource(Sd, SYSDEV_RES_IRQ, Dev->InterruptLine, 1);
        SysDeviceSetPropU32(Sd, "irq", Dev->InterruptLine);
        SysDeviceSetPropU32(Sd, "irq_pin", Dev->InterruptPin);
    }

    PciAddBarResources(Sd, Dev);

    SysDeviceSetPropU32(Sd, "pcie", Dev->IsPciE ? 1 : 0);
    if (Dev->IsPciE) {
        SysDeviceSetProp(Sd, "pcie_type", PciETypeName(Dev));
        SysDeviceSetPropU32(Sd, "link_speed", Dev->LinkSpeed);
        SysDeviceSetPropU32(Sd, "link_width", Dev->LinkWidth);
        SysDeviceSetPropU32(Sd, "max_link_speed", Dev->MaxLinkSpeed);
        SysDeviceSetPropU32(Sd, "max_link_width", Dev->MaxLinkWidth);
        SysDeviceSetPropU32(Sd, "pcie_version", Dev->PciEVersion);
    }

    SysDeviceSetPropU32(Sd, "msi_cap",     Dev->MsiCapOffset ? 1 : 0);
    SysDeviceSetPropU32(Sd, "msix_cap",    Dev->MsiXCapOffset ? 1 : 0);
    SysDeviceSetPropU32(Sd, "msi_enabled", Dev->MsiEnabled ? 1 : 0);
    SysDeviceSetPropU32(Sd, "msix_enabled",Dev->MsiXEnabled ? 1 : 0);

    KDriver *Drv = NULLPTR;
    if (Dev->ClassCode == PCI_CLASS_STORAGE && Dev->SubClass == 0x01) {
        Drv = KDriverFindByName("PataDisk");
    } else if (Dev->ClassCode == PCI_CLASS_STORAGE && Dev->SubClass == 0x06) {
        Drv = KDriverFindByName("SataDisk");
    } else if (Dev->ClassCode == PCI_CLASS_DISPLAY) {
        Drv = KDriverFindByName("Framebuffer");
    } else if (Dev->ClassCode == PCI_CLASS_BRIDGE && Dev->SubClass == 0x00) {
        Drv = KDriverFindByName("PCI");
    }

    if (Drv) SysDeviceBindDriver(Sd, Drv);
    else     SysDeviceSetState(Sd, SYSDEV_STATE_PRESENT);
}

UINT32 PciRegisterSysDevices(VOID) {
    if (!SysDeviceGetRoot()) return 0;

    if (!GPciSysRoot) {
        SysDevice *Parent = AcpiGetSysDevice();
        if (!Parent) Parent = SysDeviceGetRoot();

        GPciSysRoot = SysDeviceCreate(Parent, "PCI0",
                                       "PCI Express bus",
                                       SYSDEV_TYPE_BUS);
        if (!GPciSysRoot) return 0;

        SysDeviceSetPropU32(GPciSysRoot, "device_count", PciGetCount());
        SysDeviceSetPropU32(GPciSysRoot, "ecam", GEcam.Present ? 1 : 0);
        if (GEcam.Present) {
            SysDeviceAddResource(GPciSysRoot, SYSDEV_RES_MMIO,
                                 GEcam.Base,
                                 ((UINT64)(GEcam.EndBus - GEcam.StartBus + 1)) << 20);
            SysDeviceSetPropHex(GPciSysRoot, "ecam_base", GEcam.Base);
        }
        SysDeviceSetState(GPciSysRoot, SYSDEV_STATE_ENABLED);

        KDriver *Drv = KDriverFindByName("PCI");
        if (Drv) SysDeviceBindDriver(GPciSysRoot, Drv);
    }

    UINT32 Count = 0;
    for (PciDevice *Dev = PciDevices; Dev; Dev = Dev->Next) {
        CHAR Name[SYSDEV_NAME_MAX];
        PciMakeSysName(Dev, Name, sizeof(Name));
        if (!SysDeviceFind(Name)) {
            PciRegisterOne(Dev);
            Count++;
        }
    }

    SysDeviceSetPropU32(GPciSysRoot, "device_count", PciGetCount());
    return Count;
}

/* ============================================================================
 * PciScanSlot — force full scan of all 8 functions of a slot
 *
 * PciScanDevice() only scans functions 1-7 if Function 0 has the
 * PCI_HEADER_TYPE_MULTIFUNC bit set. Some multi-function devices
 * (PIIX3, some ICH variants) do not set this bit, causing their
 * other functions to be invisible. This function rescans the slot
 * unconditionally, adding any missing functions to the device list.
 * ============================================================================ */
VOID PciScanSlot(UINT16 Segment, UINT8 Bus, UINT8 Slot) {
    /* Function 0 must exist — otherwise the whole slot is empty. */
    if (PciReadVendorRaw(Segment, Bus, Slot, 0) == PCI_INVALID_VENDOR) return;

    for (UINT8 Func = 0; Func < 8; Func++) {
        /* Skip if already in the list. */
        if (PciFindBySegmentBusDevFunc(Segment, Bus, Slot, Func)) continue;

        /* Skip if function does not respond. */
        if (PciReadVendorRaw(Segment, Bus, Slot, Func) == PCI_INVALID_VENDOR) continue;

        /* Probe and add to the global list. */
        PciDevice *Dev = PciProbe(Segment, Bus, Slot, Func);
        if (Dev) {
            StdOutPrintf("pci: rescan found %04X:%04X at %02X:%02X.%X\n",
                         Dev->VendorId, Dev->DeviceId,
                         Bus, Slot, Func);
            /* If this is a bridge, scan its secondary bus too. */
            if ((Dev->HeaderType & 0x7F) == PCI_HEADER_TYPE_BRIDGE &&
                Dev->SecondaryBus != 0 && Dev->SecondaryBus != Bus) {
                PciScanBus(Segment, Dev->SecondaryBus);
            }
        }
    }
}

/* ============================================================================
 * Diagnostics
 * ========================================================================== */

VOID PciDump(VOID) {
    StdOutPrintf("pci: %u device(s), ECAM=%s\n",
                 DeviceCount, GEcam.Present ? "on" : "off");
    for (PciDevice *D = PciDevices; D; D = D->Next) {
        CHAR Name[64];
        PciMakeSysName(D, Name, sizeof(Name));
        StdOutPrintf("  %s %04X:%04X class=%02X:%02X prog_if=%02X %s%s\n",
                     Name, D->VendorId, D->DeviceId,
                     D->ClassCode, D->SubClass, D->ProgIf,
                     PciVendorName(D->VendorId),
                     D->IsPciE ? " [PCIe]" : "");
    }
}