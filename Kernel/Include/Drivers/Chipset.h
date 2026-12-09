#pragma once

#include <Types.h>

/* ============================================================================
 * Chipset kinds
 * ========================================================================== */
typedef enum {
    CHIPSET_UNKNOWN = 0,
    CHIPSET_PIIX3,       /* Intel 82371FB/AB — QEMU default */
    CHIPSET_ICH4,        /* Intel 82801DB */
    CHIPSET_ICH9,        /* Intel 82801IB — QEMU q35 */
    CHIPSET_Q35,         /* Intel Q35 (ICH9-based) */
    CHIPSET_AMD_8111,    /* AMD 8111 */
    CHIPSET_VIA_8237,    /* VIA VT8237 */
} ChipsetKind;

/* ============================================================================
 * Chipset capabilities
 * ========================================================================== */
#define CHIPSET_CAP_PM          (1u << 0)
#define CHIPSET_CAP_PIRQ        (1u << 1)
#define CHIPSET_CAP_IDE_TIMING  (1u << 2)
#define CHIPSET_CAP_USB_LEGACY  (1u << 3)
#define CHIPSET_CAP_SMBUS       (1u << 4)
#define CHIPSET_CAP_TCO         (1u << 5)

/* ============================================================================
 * Runtime info
 * ========================================================================== */
typedef struct {
    ChipsetKind Kind;
    UINT32      Capabilities;       /* bitmask CHIPSET_CAP_* */
    
    /* PCI coordinates of the ISA bridge (function 0) */
    UINT16      PciVendorId;
    UINT16      PciDeviceId;
    UINT8       PciBus;
    UINT8       PciSlot;
    
    /* I/O bases (0 if not present) */
    UINT16      PmBase;             /* PM I/O block base */
    UINT16      SmbusBase;          /* SMBus I/O base */
    UINT16      GamePortBase;       /* Game port base */
    
    /* MMIO bases */
    UINT64      IdeMmioBase;        /* IDE MMIO (AHCI mode) */
    
    /* Human-readable name */
    CHAR        Name[32];
} ChipsetInfo;

typedef struct ChipsetOps {
    /* --- Identification --- */
    CONST CHAR *Name;
    ChipsetKind Kind;
    UINT32      Capabilities;
    
    /* ====================================================================
     * Power Management
     * ==================================================================== */
    
    INT  (*PmInit)(VOID);
    
    BOOL (*PmIsReady)(VOID);
    
    UINT16 (*PmGetBase)(VOID);
    
    UINT32 (*PmRead)(UINT16 Offset, UINT8 Width);
    VOID   (*PmWrite)(UINT16 Offset, UINT32 Value, UINT8 Width);
    
    /* Shutdown via PM (SLP_TYP = 5). */
    VOID   (*PmShutdown)(VOID);
    
    /* Sleep via PM (SLP_TYP = 1..4). */
    VOID   (*PmSleep)(UINT8 SlpTyp);
    
    /* ====================================================================
     * PIRQ Routing (ISA legacy interrupts)
     * ==================================================================== */
    
    INT  (*PirqSetRoute)(UINT8 PirqPin, UINT8 Irq);
    
    INT  (*PirqGetRoute)(UINT8 PirqPin, UINT8 *OutIrq);
    
    /* ====================================================================
     * IDE Controller
     * ==================================================================== */
    
    INT  (*IdeSetTiming)(UINT8 Channel, UINT8 Mode);
    
    INT  (*IdeSetNativeMode)(VOID);
    
    /* ====================================================================
     * USB Legacy Support
     * ==================================================================== */
    
    INT  (*UsbLegacyEnable)(VOID);
    INT  (*UsbLegacyDisable)(VOID);
    BOOL (*UsbLegacyIsEnabled)(VOID);
    
    /* ====================================================================
     * SMBus
     * ==================================================================== */
    
    INT  (*SmbusInit)(VOID);
    INT  (*SmbusReadByte)(UINT8 Addr, UINT8 Cmd, UINT8 *Out);
    INT  (*SmbusWriteByte)(UINT8 Addr, UINT8 Cmd, UINT8 Value);
    
    /* ====================================================================
     * Chipset-specific reset
     * ==================================================================== */
    
    VOID (*Reset)(VOID);
    
} ChipsetOps;

/* ============================================================================
 * Public API
 * ========================================================================== */

VOID ChipsetInit(VOID);

CONST ChipsetOps *ChipsetGetOps(VOID);

CONST ChipsetInfo *ChipsetGetInfo(VOID);

BOOL ChipsetIsPresent(VOID);

CONST CHAR *ChipsetKindName(ChipsetKind K);

/* ============================================================================
 * Safe wrappers
 * ========================================================================== */

INT      ChipsetPmInit(VOID);
BOOL     ChipsetPmIsReady(VOID);
UINT16   ChipsetPmGetBase(VOID);
UINT32   ChipsetPmRead(UINT16 Offset, UINT8 Width);
VOID     ChipsetPmWrite(UINT16 Offset, UINT32 Value, UINT8 Width);
VOID     ChipsetPmShutdown(VOID);
VOID     ChipsetPmSleep(UINT8 SlpTyp);

INT      ChipsetPirqSet(UINT8 Pin, UINT8 Irq);
INT      ChipsetPirqGet(UINT8 Pin, UINT8 *OutIrq);

INT      ChipsetIdeSetTiming(UINT8 Channel, UINT8 Mode);
INT      ChipsetIdeNativeMode(VOID);

INT      ChipsetUsbLegacyEnable(VOID);
INT      ChipsetUsbLegacyDisable(VOID);

VOID     ChipsetReset(VOID);

/* ============================================================================
 * Registration
 * ========================================================================== */
INT ChipsetRegisterOps(CONST ChipsetOps *Ops);