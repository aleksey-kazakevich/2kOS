#include <Drivers/Chipset/Piix3.h>
#include <Drivers/Chipset.h>
#include <Drivers/Pci.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Return.h>

/* ============================================================================
 * State
 * ========================================================================== */
STATIC CONST ChipsetOps *GActiveOps = NULLPTR;
STATIC ChipsetInfo       GInfo      = {0};
STATIC BOOL              GInitDone  = FALSE;

VOID ChipsetInit(VOID) {
    if (GInitDone) return;
    GInitDone = TRUE;

    StdOutPrintf("chipset: probing known chipsets...\n");

    /* 1. Try PIIX3 */
    INT Rc = Piix3Init();
    if (Rc == SUCCESS) {
        StdOutPrintf("chipset: PIIX3 detected and initialized\n");
        /* Piix3Init() already called ChipsetRegisterOps(&Piix3Ops) */
    }

    if (!GActiveOps) {
        StdOutPrintf("chipset: no known chipset detected\n");
        return;
    }

    if (GActiveOps->PmInit) {
        Rc = GActiveOps->PmInit();
        if (Rc == SUCCESS) {
            GInfo.Capabilities |= CHIPSET_CAP_PM;
            if (GActiveOps->PmGetBase) {
                GInfo.PmBase = GActiveOps->PmGetBase();
            }
            StdOutPrintf("chipset: PM initialized (base=0x%X)\n", GInfo.PmBase);
        } else {
            StdWarnPrintf("chipset: PM init failed (%d)\n", Rc);
        }
    }

    StdOutPrintf("chipset: using %s\n", GActiveOps->Name);
}

/* ============================================================================
 * Accessors
 * ========================================================================== */
CONST ChipsetOps  *ChipsetGetOps(VOID)  { return GActiveOps; }
CONST ChipsetInfo *ChipsetGetInfo(VOID) { return &GInfo; }
BOOL ChipsetIsPresent(VOID)             { return GActiveOps != NULLPTR; }

CONST CHAR *ChipsetKindName(ChipsetKind K) {
    switch (K) {
    case CHIPSET_PIIX3:    return "PIIX3";
    case CHIPSET_ICH4:     return "ICH4";
    case CHIPSET_ICH9:     return "ICH9";
    case CHIPSET_Q35:      return "Q35";
    case CHIPSET_AMD_8111: return "AMD-8111";
    case CHIPSET_VIA_8237: return "VIA-8237";
    default:               return "unknown";
    }
}

/* ============================================================================
 * Safe wrappers — NULL-safe
 * ========================================================================== */
INT ChipsetPmInit(VOID) {
    if (!GActiveOps || !GActiveOps->PmInit) return NOT_SUPPORTED;
    return GActiveOps->PmInit();
}

BOOL ChipsetPmIsReady(VOID) {
    if (!GActiveOps || !GActiveOps->PmIsReady) return FALSE;
    return GActiveOps->PmIsReady();
}

UINT16 ChipsetPmGetBase(VOID) {
    if (!GActiveOps || !GActiveOps->PmGetBase) return 0;
    return GActiveOps->PmGetBase();
}

UINT32 ChipsetPmRead(UINT16 Offset, UINT8 Width) {
    if (!GActiveOps || !GActiveOps->PmRead) return 0;
    return GActiveOps->PmRead(Offset, Width);
}

VOID ChipsetPmWrite(UINT16 Offset, UINT32 Value, UINT8 Width) {
    if (!GActiveOps || !GActiveOps->PmWrite) return;
    GActiveOps->PmWrite(Offset, Value, Width);
}

VOID ChipsetPmShutdown(VOID) {
    if (!GActiveOps || !GActiveOps->PmShutdown) return;
    GActiveOps->PmShutdown();
}

VOID ChipsetPmSleep(UINT8 SlpTyp) {
    if (!GActiveOps || !GActiveOps->PmSleep) return;
    GActiveOps->PmSleep(SlpTyp);
}

INT ChipsetPirqSet(UINT8 Pin, UINT8 Irq) {
    if (!GActiveOps || !GActiveOps->PirqSetRoute) return NOT_SUPPORTED;
    return GActiveOps->PirqSetRoute(Pin, Irq);
}

INT ChipsetPirqGet(UINT8 Pin, UINT8 *OutIrq) {
    if (!GActiveOps || !GActiveOps->PirqGetRoute) return NOT_SUPPORTED;
    return GActiveOps->PirqGetRoute(Pin, OutIrq);
}

INT ChipsetIdeSetTiming(UINT8 Channel, UINT8 Mode) {
    if (!GActiveOps || !GActiveOps->IdeSetTiming) return NOT_SUPPORTED;
    return GActiveOps->IdeSetTiming(Channel, Mode);
}

INT ChipsetIdeNativeMode(VOID) {
    if (!GActiveOps || !GActiveOps->IdeSetNativeMode) return NOT_SUPPORTED;
    return GActiveOps->IdeSetNativeMode();
}

INT ChipsetUsbLegacyEnable(VOID) {
    if (!GActiveOps || !GActiveOps->UsbLegacyEnable) return NOT_SUPPORTED;
    return GActiveOps->UsbLegacyEnable();
}

INT ChipsetUsbLegacyDisable(VOID) {
    if (!GActiveOps || !GActiveOps->UsbLegacyDisable) return NOT_SUPPORTED;
    return GActiveOps->UsbLegacyDisable();
}

VOID ChipsetReset(VOID) {
    if (!GActiveOps || !GActiveOps->Reset) return;
    GActiveOps->Reset();
}

INT ChipsetRegisterOps(CONST ChipsetOps *Ops) {
    if (!Ops) return INCORRECT_VALUE;
    GActiveOps = Ops;
    GInfo.Kind = Ops->Kind;
    GInfo.Capabilities = Ops->Capabilities;
    StrnCpy(GInfo.Name, Ops->Name, sizeof(GInfo.Name) - 1);
    return SUCCESS;
}