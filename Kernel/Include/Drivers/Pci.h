#pragma once

#include <SysDevice.h>
#include <Types.h>

/* ============================================================================
 * PCI / PCIe constants
 * ========================================================================== */

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC
#define PCI_INVALID_VENDOR 0xFFFF

/* Standard capability IDs (config space 0x40..0xFF) */
#define PCI_CAP_ID_PM       0x01
#define PCI_CAP_ID_MSI      0x05
#define PCI_CAP_ID_VENDOR   0x09
#define PCI_CAP_ID_PCIX     0x07
#define PCI_CAP_ID_HT       0x08
#define PCI_CAP_ID_VNDR     0x09
#define PCI_CAP_ID_DEBUG    0x0A
#define PCI_CAP_ID_CCRC     0x0C
#define PCI_CAP_ID_SHPC     0x0D
#define PCI_CAP_ID_PCIe     0x10
#define PCI_CAP_ID_MSIX     0x11
#define PCI_CAP_ID_SATA     0x12
#define PCI_CAP_ID_AF       0x13

/* PCIe extended capability IDs (config space 0x100+) */
#define PCI_EXT_CAP_ID_AER      0x0001
#define PCI_EXT_CAP_ID_VC       0x0002
#define PCI_EXT_CAP_ID_DSN      0x0003
#define PCI_EXT_CAP_ID_PB       0x0004
#define PCI_EXT_CAP_ID_VMF      0x0008
#define PCI_EXT_CAP_ID_RCRB     0x000A
#define PCI_EXT_CAP_ID_ACS      0x000D
#define PCI_EXT_CAP_ID_ARI      0x000E
#define PCI_EXT_CAP_ID_ATS      0x000F
#define PCI_EXT_CAP_ID_SRIOV    0x0010
#define PCI_EXT_CAP_ID_MRIOV    0x0011
#define PCI_EXT_CAP_ID_MULTICAST 0x0012
#define PCI_EXT_CAP_ID_PRI      0x0013
#define PCI_EXT_CAP_ID_AMD_XXX  0x0014
#define PCI_EXT_CAP_ID_RESBAR   0x0015
#define PCI_EXT_CAP_ID_DPC      0x001D
#define PCI_EXT_CAP_ID_LMR      0x001E
#define PCI_EXT_CAP_ID_HIER_ID  0x001F
#define PCI_EXT_CAP_ID_ACS2     0x0021

/* MSI control bits */
#define PCI_MSI_FLAGS_ENABLE        (1 << 16)
#define PCI_MSI_FLAGS_64BIT         (1 << 15)
#define PCI_MSI_FLAGS_MASKABLE      (1 << 14)
#define PCI_MSI_FLAGS_VECTOR_MASK   0xFFFF
#define PCI_MSI_FLAGS_LEVEL         (1 << 17)

/* MSI-X control bits */
#define PCI_MSIX_FLAGS_ENABLE       (1 << 15)
#define PCI_MSIX_FLAGS_MASKALL      (1 << 14)
#define PCI_MSIX_FLAGS_TABLE_SIZE   0x7FF

/* MSI address (xAPIC) */
#define PCI_MSI_ADDRESS_APIC_BASE   0xFEE00000

/* Command register bits */
#define PCI_CMD_IO_SPACE            (1u << 0)
#define PCI_CMD_MEM_SPACE           (1u << 1)
#define PCI_CMD_BUS_MASTER          (1u << 2)
#define PCI_CMD_SPECIAL_CYCLE       (1u << 3)
#define PCI_CMD_MEM_WRITE_INV       (1u << 4)
#define PCI_CMD_VGA_PALETTE_SNOOP   (1u << 5)
#define PCI_CMD_PARITY_ERROR        (1u << 6)
#define PCI_CMD_SERR_ENABLE         (1u << 8)
#define PCI_CMD_FAST_BACK_TO_BACK   (1u << 9)
#define PCI_CMD_INTX_DISABLE        (1u << 10)

/* Header types */
#define PCI_HEADER_TYPE_DEVICE      0x00
#define PCI_HEADER_TYPE_BRIDGE      0x01
#define PCI_HEADER_TYPE_CARDBUS     0x02
#define PCI_HEADER_TYPE_MULTIFUNC   0x80

/* Class codes */
#define PCI_CLASS_STORAGE          0x01
#define PCI_CLASS_NETWORK          0x02
#define PCI_CLASS_DISPLAY          0x03
#define PCI_CLASS_MULTIMEDIA       0x04
#define PCI_CLASS_MEMORY           0x05
#define PCI_CLASS_BRIDGE           0x06
#define PCI_CLASS_COMM             0x07
#define PCI_CLASS_PERIPHERAL       0x08
#define PCI_CLASS_INPUT            0x09
#define PCI_CLASS_DOCKING          0x0A
#define PCI_CLASS_PROCESSOR        0x0B
#define PCI_CLASS_SERIAL           0x0C
#define PCI_CLASS_WIRELESS         0x0D
#define PCI_CLASS_INTELLIGENT_IO   0x0E
#define PCI_CLASS_SATELLITE        0x0F
#define PCI_CLASS_CRYPTO           0x10
#define PCI_CLASS_SIGNAL           0x11
#define PCI_CLASS_UNDEFINED        0xFF

/* ============================================================================
 * MSI / MSI-X capability structures
 * ========================================================================== */

typedef struct {
    UINT8 CapId;
    UINT8 NextPtr;
    UINT16 MsgControl;
    UINT32 MsgAddr;
    UINT32 MsgAddrHi;
    UINT16 MsgData;
    UINT16 Reserved;
    UINT32 MaskBits;
    UINT32 PendingBits;
} ATTRIBUTE(packed) PciMsi;

typedef struct {
    UINT8 CapId;
    UINT8 NextPtr;
    UINT16 MsgControl;
    UINT32 TableOffset;
    UINT32 PbaOffset;
} ATTRIBUTE(packed) PciMsiX;

/* One entry in the MSI-X table (16 bytes). */
typedef struct {
    UINT32 AddrLo;
    UINT32 AddrHi;
    UINT32 Data;
    UINT32 VectorControl;
} ATTRIBUTE(packed) PciMsiXTableEntry;

/* ============================================================================
 * PciDevice
 * ========================================================================== */

typedef struct PciDevice {
    /* Identification */
    UINT16 Segment;             /* PCI segment group (0 = default) */
    UINT8  Bus;
    UINT8  Slot;
    UINT8  Function;

    /* Standard config (first 0x40 bytes) */
    UINT16 VendorId;
    UINT16 DeviceId;
    UINT16 Command;
    UINT16 Status;
    UINT8  RevisionId;
    UINT8  ProgIf;
    UINT8  SubClass;
    UINT8  ClassCode;
    UINT8  CacheLine;
    UINT8  LatencyTimer;
    UINT8  HeaderType;
    UINT8  Bist;

    /* BARs */
    UINT64 Bars[6];
    UINT64 BarSizes[6];
    UINT8  BarTypes[6];         /* 0=mem32, 1=mem64, 2=io, 0xFF=consumed by mem64 */

    /* Bridge (header type 1) */
    UINT8  PrimaryBus;
    UINT8  SecondaryBus;
    UINT8  SubordinateBus;

    /* Interrupt */
    UINT8  InterruptLine;
    UINT8  InterruptPin;

    /* PCIe */
    BOOL   IsPciE;
    UINT8  PciECapOffset;
    UINT8  PciEType;
    UINT8  PciEVersion;
    UINT8  LinkSpeed;
    UINT8  MaxLinkSpeed;
    UINT16 LinkWidth;
    UINT16 MaxLinkWidth;

    /* MSI / MSI-X */
    UINT8  MsiCapOffset;
    UINT8  MsiXCapOffset;
    UINT16 MsiXTableSize;
    BOOL   MsiEnabled;
    BOOL   MsiXEnabled;

    /* Linked list */
    struct PciDevice *Next;
} PciDevice;

/* ============================================================================
 * Config space access
 *
 * PciRead / PciWrite: 32-bit access, legacy (0xCF8) or ECAM, depending
 * on what the platform exposes. Both go through PciReadConfig /
 * PciWriteConfig internally.
 *
 * PciReadConfig / PciWriteConfig: width-aware access (1/2/4 bytes).
 * Use these for PCIe extended capabilities (offset 0x100+) — they
 * require ECAM.
 * ========================================================================== */

UINT32 PciRead (PciDevice *Dev, UINT16 Offset);
VOID   PciWrite(PciDevice *Dev, UINT16 Offset, UINT32 Value);

UINT32 PciReadConfig (PciDevice *Dev, UINT16 Offset, UINT8 Width);
VOID   PciWriteConfig(PciDevice *Dev, UINT16 Offset, UINT32 Value, UINT8 Width);

/* ============================================================================
 * Lifecycle
 * ========================================================================== */

VOID PciInit(VOID);
INT  PciScan(VOID);
INT  PciRescan(VOID);           /* like PciScan, but preserves existing devs */

/* ============================================================================
 * Discovery
 * ========================================================================== */

PciDevice *PciFind(UINT16 VendorId, UINT16 DeviceId);
PciDevice *PciFindClass(UINT8 ClassCode, UINT8 SubClass);
PciDevice *PciFindBySegmentBusDevFunc(UINT16 Segment, UINT8 Bus,
                                       UINT8 Slot, UINT8 Func);

/* ============================================================================
 * Capabilities
 * ========================================================================== */

UINT8 PciFindCap(PciDevice *Dev, UINT8 CapId);          /* 0x40..0xFF */
UINT16 PciFindExtCap(PciDevice *Dev, UINT16 ExtCapId);  /* 0x100+ */

/* ============================================================================
 * Command register
 * ========================================================================== */

VOID PciEnable(PciDevice *Dev);              /* IO+MMIO+BM */
VOID PciEnableIoSpace(PciDevice *Dev);
VOID PciEnableMemorySpace(PciDevice *Dev);
VOID PciEnableBusmaster(PciDevice *Dev);
VOID PciDisableBusmaster(PciDevice *Dev);
VOID PciDisableIntx(PciDevice *Dev);
VOID PciEnableIntx(PciDevice *Dev);

/* ============================================================================
 * MSI / MSI-X
 * ========================================================================== */

/*
 * PciEnableMsi: program legacy MSI (one vector).
 * ApicId is the destination LAPIC ID. Only works for ApicId < 256;
 * for x2APIC IDs >= 256 you need MSI-X + IOMMU interrupt remapping.
 */
INT PciEnableMsi(PciDevice *Dev, UINT8 Vector, UINT32 ApicId);
VOID PciDisableMsi(PciDevice *Dev);

/*
 * PciEnableMsiX: program MSI-X with NumVectors vectors starting at
 * VectorBase. Each vector I goes to VectorBase + I, delivered to ApicId.
 * The first NumVectors entries of the MSI-X table are overwritten;
 * the rest are left masked.
 */
INT PciEnableMsiX(PciDevice *Dev, INT NumVectors, UINT8 VectorBase, UINT32 ApicId);
VOID PciDisableMsiX(PciDevice *Dev);

/* Mask/unmask individual MSI-X vectors (index into the table). */
INT PciMsiXMask(PciDevice *Dev, UINT32 Index);
INT PciMsiXUnmask(PciDevice *Dev, UINT32 Index);
INT PciMsiXMaskAll(PciDevice *Dev);
INT PciMsiXUnmaskAll(PciDevice *Dev);

/* ============================================================================
 * Enumeration / helpers
 * ========================================================================== */

PciDevice *PciGetFirst(VOID);
PciDevice *PciGetNext(PciDevice *Dev);
UINT32     PciGetCount(VOID);

BOOL PciEIsActive(PciDevice *Dev);
CONST CHAR *PciETypeName(PciDevice *Dev);
UINT8  PciEGetSpeed(PciDevice *Dev);
UINT16 PciEGetWidth(PciDevice *Dev);

CONST CHAR *PciVendorName(UINT16 VendorId);
CONST CHAR *PciClassName(UINT8 ClassCode, UINT8 SubClass);

/* ============================================================================
 * SysDevice
 * ========================================================================== */

UINT32     PciRegisterSysDevices(VOID);
SysDevice *PciGetSysDevice(VOID);

/* ============================================================================
 * Diagnostics
 * ========================================================================== */

VOID PciDump(VOID);   /* dump all devices to stdout */

/*
 * Force a full rescan of all 8 functions of a given PCI slot.
 *
 * Some multi-function devices (notably Intel PIIX3) do not set the
 * multifunction bit in Function 0's Header Type, causing the initial
 * PciInit() scan to miss Functions 1-7. Chipset drivers that know
 * they are sitting on such a device call this to pick up the rest.
 *
 * Safe to call even if some functions are already in the device list:
 * duplicates are skipped.
 */
VOID PciScanSlot(UINT16 Segment, UINT8 Bus, UINT8 Slot);

UINT32 PciLegacyRead(UINT16 Segment, UINT8 Bus, UINT8 Slot,
                            UINT8 Func, UINT8 Offset);

VOID PciLegacyWrite(UINT16 Segment, UINT8 Bus, UINT8 Slot,
                           UINT8 Func, UINT8 Offset, UINT32 Value);