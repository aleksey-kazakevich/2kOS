#pragma once

#include <Types.h>

/* ============================================================================
 * ACPI core
 * ========================================================================== */

#define ACPI_RSDP_SIGNATURE      "RSD PTR "
#define ACPI_RSDP_V1_SIZE        20
#define ACPI_RSDP_V2_SIZE        36

/*
 * Maximum number of tables we keep in the registry. 96 is enough for
 * every realistic machine; QEMU usually reports < 20. Tables beyond
 * this limit are still reachable via AcpiFindTable() (XSDT/RSDT walk),
 * they are only absent from AcpiEnumerateAll / AcpiGetTable(idx).
 */
#define ACPI_TABLE_MAX           96

/* Standard ACPI signatures (4 chars, not NUL-terminated) */
#define ACPI_SIG_FADT            "FACP"
#define ACPI_SIG_MADT            "APIC"
#define ACPI_SIG_HPET            "HPET"
#define ACPI_SIG_MCFG            "MCFG"
#define ACPI_SIG_DMAR            "DMAR"
#define ACPI_SIG_IVRS            "IVRS"
#define ACPI_SIG_SRAT            "SRAT"
#define ACPI_SIG_SLIT            "SLIT"
#define ACPI_SIG_BERT            "BERT"
#define ACPI_SIG_HEST            "HEST"
#define ACPI_SIG_EINJ            "EINJ"
#define ACPI_SIG_ERST            "ERST"
#define ACPI_SIG_ASF             "ASF!"
#define ACPI_SIG_SPMI            "SPMI"
#define ACPI_SIG_WDAT            "WDAT"
#define ACPI_SIG_BGRT            "BGRT"
#define ACPI_SIG_FPDT            "FPDT"
#define ACPI_SIG_PCCT            "PCCT"
#define ACPI_SIG_NFIT            "NFIT"

/* ============================================================================
 * ACPI System Descriptor Table Header
 * ========================================================================== */

typedef struct {
    CHAR     Signature[4];
    UINT32   Length;
    UINT8    Revision;
    UINT8    Checksum;
    CHAR     OemId[6];
    CHAR     OemTableId[8];
    UINT32   OemRevision;
    UINT32   CreatorId;
    UINT32   CreatorRevision;
} ATTRIBUTE(packed) SDTHeader;

/* ============================================================================
 * RSDP
 * ========================================================================== */

typedef struct {
    CHAR     Signature[8];
    UINT8    Checksum;
    CHAR     OemId[6];
    UINT8    Revision;
    UINT32   RsdtAddress;
} ATTRIBUTE(packed) RSDPV1;

typedef struct {
    RSDPV1   V1;
    UINT32   Length;
    UINT64   XsdtAddress;
    UINT8    ExtendedChecksum;
    UINT8    Reserved[3];
} ATTRIBUTE(packed) RSDPV2;

/* ============================================================================
 * RSDT / XSDT
 * ========================================================================== */

typedef struct {
    SDTHeader Header;
    UINT32    Entries[];
} ATTRIBUTE(packed) RSDT;

typedef struct {
    SDTHeader Header;
    UINT64    Entries[];
} ATTRIBUTE(packed) XSDT;

/* ============================================================================
 * FADT
 * ========================================================================== */

typedef struct {
    SDTHeader Header;
    UINT32    FirmwareCtrl;
    UINT32    Dsdt;
    UINT8     Reserved;
    UINT8     PreferredPmProfile;
    UINT16    SciInt;
    UINT32    SmiCmd;
    UINT8     AcpiEnable;
    UINT8     AcpiDisable;
    UINT8     S4BiosReq;
    UINT8     PstateCnt;
    UINT32    Pm1aEvtBlk;
    UINT32    Pm1bEvtBlk;
    UINT32    Pm1aCntBlk;
    UINT32    Pm1bCntBlk;
    UINT32    Pm2CntBlk;
    UINT32    PmTmrBlk;
    UINT32    Gpe0Blk;
    UINT32    Gpe1Blk;
    UINT8     Pm1EvtLen;
    UINT8     Pm1CntLen;
    UINT8     Pm2CntLen;
    UINT8     PmTmrLen;
    UINT8     Gpe0BlkLen;
    UINT8     Gpe1BlkLen;
    UINT8     Gpe1Base;
    UINT8     CstCnt;
    UINT16    PLvl2Lat;
    UINT16    PLvl3Lat;
    UINT16    FlushSize;
    UINT16    FlushStride;
    UINT8     DutyOffset;
    UINT8     DutyWidth;
    UINT8     DayAlrm;
    UINT8     MonAlrm;
    UINT8     Century;
    UINT16    IapcBootArch;
    UINT8     Reserved2;
    UINT32    Flags;
    UINT8     ResetReg[12];      /* Generic Address Structure */
    UINT8     ResetValue;
    UINT8     Reserved3[3];
    UINT64    XFirmwareCtrl;
    UINT64    XDsdt;
    UINT8     XPm1aEvtBlk[12];
    UINT8     XPm1bEvtBlk[12];
    UINT8     XPm1aCntBlk[12];
    UINT8     XPm1bCntBlk[12];
    UINT8     XPm2CntBlk[12];
    UINT8     XPmTmrBlk[12];
    UINT8     XGpe0Blk[12];
    UINT8     XGpe1Blk[12];
    UINT8     XGpe0BlkLen;
    UINT8     XGpe1BlkLen;
    UINT8     XGpe1Base;
    UINT8     Reserved4;
    UINT32    ApicBusFreq;
    UINT32    HpetFreq;
} ATTRIBUTE(packed) FADT;

/* ============================================================================
 * MADT
 * ========================================================================== */

#define MADT_TYPE_LOCAL_APIC              0
#define MADT_TYPE_IO_APIC                  1
#define MADT_TYPE_INT_SOURCE_OVERRIDE       2
#define MADT_TYPE_NMI_SOURCE                3
#define MADT_TYPE_LOCAL_APIC_NMI            4
#define MADT_TYPE_LOCAL_APIC_ADDR_OVERRIDE  5
#define MADT_TYPE_IO_SAPIC                  6
#define MADT_TYPE_LOCAL_SAPIC               7
#define MADT_TYPE_PLATFORM_INT_SOURCE       8
#define MADT_TYPE_PROCESSOR_LOCAL_X2APIC    9
#define MADT_TYPE_LOCAL_X2APIC_NMI          10

typedef struct {
    SDTHeader Header;
    UINT32    LocalApicAddress;
    UINT32    Flags;
} ATTRIBUTE(packed) MADT;

typedef struct {
    UINT8 Type;
    UINT8 Length;
} ATTRIBUTE(packed) MADTEntryHeader;

typedef struct {
    MADTEntryHeader Header;
    UINT8  AcpiProcessorId;
    UINT8  ApicId;
    UINT32 Flags;
} ATTRIBUTE(packed) MADTLocalApic;

typedef struct {
    MADTEntryHeader Header;
    UINT16 Reserved;
    UINT32 LocalX2ApicId;
    UINT32 Flags;
    UINT32 AcpiProcessorUid;
} ATTRIBUTE(packed) MADTLocalX2Apic;

typedef struct {
    MADTEntryHeader Header;
    UINT8  IoApicId;
    UINT8  Reserved;
    UINT32 IoApicAddress;
    UINT32 GlobalSystemInterruptBase;
} ATTRIBUTE(packed) MADTIoApic;

typedef struct {
    MADTEntryHeader Header;
    UINT8  Bus;
    UINT8  Source;
    UINT32 GlobalSystemInterrupt;
    UINT16 Flags;
} ATTRIBUTE(packed) MADTIntSourceOverride;

/* ============================================================================
 * HPET
 * ========================================================================== */

typedef struct {
    SDTHeader Header;
    UINT8     HardwareRevId;
    UINT8     ComparatorCount : 5;
    UINT8     CounterSize     : 1;
    UINT8     Reserved        : 1;
    UINT8     LegacyRoute     : 1;
    UINT16    PciVendorId;
    UINT8     AddressSpaceId;
    UINT8     RegisterBitWidth;
    UINT8     RegisterBitOffset;
    UINT8     Reserved2;
    UINT64    BaseAddress;
    UINT8     HpetNumber;
    UINT16    MinimumTick;
    UINT8     PageProtection;
} ATTRIBUTE(packed) HPET;

#define HPET_REG_CAPABILITIES       0x00
#define HPET_REG_CONFIG             0x10
#define HPET_REG_COUNTER            0xF0
#define HPET_REG_TIMER0_CONFIG      0x100
#define HPET_REG_TIMER0_COMPARATOR  0x108

#define HPET_CONFIG_ENABLE          (1ULL << 0)
#define HPET_CONFIG_LEGACY          (1ULL << 1)

/* ============================================================================
 * MCFG
 * ========================================================================== */

typedef struct {
    SDTHeader Header;
    UINT64    Reserved;
} ATTRIBUTE(packed) MCFG;

typedef struct {
    UINT64    BaseAddress;
    UINT16    PciSegmentGroup;
    UINT8     StartBus;
    UINT8     EndBus;
    UINT32    Reserved;
} ATTRIBUTE(packed) MCFGEntry;

/* ============================================================================
 * DMAR — Intel VT-d DMA Remapping Reporting
 *
 * ACPI 6.x, VT-d spec section 8.1.1.
 *
 * DMAR layout:
 *   SDTHeader
 *   UINT8  HostAddressWidth    (e.g. 39 for 4-level, 48 for 5-level)
 *   UINT8  Flags               (bit0 = INTR_REMAP, bit1 = X2APIC_OPT_OUT)
 *   UINT8  Reserved[10]
 *   Entries[]                  (DRHD / RMRR / ATSR / RHSA)
 *
 * Each entry:
 *   UINT16 Type
 *   UINT16 Length               (includes the 4-byte header)
 *   ... type-specific ...
 *
 * DMAR_DRHD entry layout:
 *   UINT8  Flags                (bit0 = INCLUDE_PCI_ALL)
 *   UINT8  Reserved
 *   UINT16 Segment
 *   UINT64 RegisterBase         (physical MMIO of the IOMMU)
 *   DeviceScope[]               (optional, only if not INCLUDE_PCI_ALL)
 *
 * DMAR_RMRR entry layout:
 *   UINT8  Reserved[2]
 *   UINT16 Segment
 *   UINT64 BaseAddress
 *   UINT64 EndAddress
 *   DeviceScope[]
 *
 * DMAR_ATSR entry layout:
 *   UINT8  Flags
 *   UINT8  Reserved
 *   UINT16 Segment
 *   DeviceScope[]
 *
 * DmarDeviceScope:
 *   UINT8  Type                 (1 = PCI endpoint, 2 = PCI sub-hierarchy,
 *                                 3 = IOAPIC, 4 = MSI-capable HPET, 5 = ACPI NS)
 *   UINT8  Length               (must be 8 for PCI)
 *   UINT8  Reserved[2]
 *   UINT8  EnumerationId
 *   UINT8  StartBusNumber
 *   UINT8  Path[2]              (dev:func packed, dev<<3 | func)
 * ========================================================================== */

#define DMAR_TYPE_DRHD              0
#define DMAR_TYPE_RMRR              1
#define DMAR_TYPE_ATSR              2
#define DMAR_TYPE_RHSA              3
#define DMAR_TYPE_ANDD              4
#define DMAR_TYPE_SATC              5
#define DMAR_TYPE_SIDP              6

#define DMAR_DRHD_FLAG_INCLUDE_PCI_ALL  (1u << 0)
#define DMAR_FLAG_INTR_REMAP            (1u << 0)
#define DMAR_FLAG_X2APIC_OPT_OUT        (1u << 1)

#define DMAR_SCOPE_PCI_ENDPOINT         1
#define DMAR_SCOPE_PCI_SUB_HIERARCHY    2
#define DMAR_SCOPE_IOAPIC               3
#define DMAR_SCOPE_MSI_HPET             4
#define DMAR_SCOPE_ACPI_NAMESPACE       5

typedef struct {
    UINT16 Type;
    UINT16 Length;
} ATTRIBUTE(packed) DmarEntryHeader;

typedef struct {
    UINT8  Type;
    UINT8  Length;
    UINT8  Reserved[2];
    UINT8  EnumerationId;
    UINT8  StartBusNumber;
    UINT8  Path[2];
} ATTRIBUTE(packed) DmarDeviceScope;

typedef struct {
    DmarEntryHeader Header;
    UINT8  Flags;
    UINT8  Reserved;
    UINT16 Segment;
    UINT64 RegisterBase;
    /* DmarDeviceScope scopes[]; */
} ATTRIBUTE(packed) DmarDrhd;

typedef struct {
    DmarEntryHeader Header;
    UINT8  Reserved[2];
    UINT16 Segment;
    UINT64 BaseAddress;
    UINT64 EndAddress;
    /* DmarDeviceScope scopes[]; */
} ATTRIBUTE(packed) DmarRmrr;

typedef struct {
    DmarEntryHeader Header;
    UINT8  Flags;
    UINT8  Reserved;
    UINT16 Segment;
    /* DmarDeviceScope scopes[]; */
} ATTRIBUTE(packed) DmarAtsr;

typedef struct {
    SDTHeader Header;
    UINT8     HostAddressWidth;
    UINT8     Flags;
    UINT8     Reserved[10];
    /* Entries[]; */
} ATTRIBUTE(packed) DMAR;

/* ============================================================================
 * IVRS — AMD I/O Virtualization Reporting Structure
 *
 * AMD I/O Virtualization Technology (IOMMU) spec, section 5.2.
 *
 * IVRS layout:
 *   SDTHeader
 *   UINT32 IoVirtualizationInfo
 *   UINT8  Reserved[8]
 *   Entries[]
 *
 * Entries:
 *   IVHD (type 0x10..0x14, 0x40..0x44) — one IOMMU
 *   IVMD (type 0x20..0x23, 0x30..0x33) — one memory range
 *
 * IVHD type 0x10/0x11 (legacy, 24-byte header):
 *   UINT8  Type
 *   UINT8  Flags
 *   UINT16 Length
 *   UINT16 DeviceId           (BDF of IOMMU)
 *   UINT16 CapabilityOffset
 *   UINT64 BaseAddress        (MMIO)
 *   UINT16 PciSegmentGroup
 *   UINT16 IommuInfo
 *   UINT8  IommuAttributes[4]  (EFR)
 *   UINT64 EfrRegisterImage    (only type 0x11)
 *   DeviceEntry[]              (type-specific)
 *
 * IVHD type 0x40..0x44 (modern, 32-byte header):
 *   UINT8  Type
 *   UINT8  Flags
 *   UINT16 Length
 *   UINT16 DeviceId
 *   UINT16 CapabilityOffset
 *   UINT64 BaseAddress
 *   UINT16 PciSegmentGroup
 *   UINT16 IommuInfo
 *   UINT32 IommuAttributes
 *   UINT64 EfrRegisterImage
 *   UINT64 EfrRegisterImage2
 *   DeviceEntry[]
 *
 * IVMD:
 *   UINT8  Type
 *   UINT8  Flags
 *   UINT16 Length
 *   UINT16 DeviceId
 *   UINT16 AuxiliaryData
 *   UINT64 BaseAddress
 *   UINT64 MemoryLength
 *   UINT16 PciSegmentGroup
 *   UINT16 Reserved
 * ========================================================================== */

#define IVRS_TYPE_IVHD_10       0x10
#define IVRS_TYPE_IVHD_11       0x11
#define IVRS_TYPE_IVHD_40       0x40
#define IVRS_TYPE_IVHD_41       0x41
#define IVRS_TYPE_IVHD_42       0x42
#define IVRS_TYPE_IVHD_43       0x43
#define IVRS_TYPE_IVHD_44       0x44
#define IVRS_TYPE_IVMD_ALL      0x20
#define IVRS_TYPE_IVMD_SPEC     0x21
#define IVRS_TYPE_IVMD_RANGE    0x22
#define IVRS_TYPE_IVMD_ALL_30   0x30
#define IVRS_TYPE_IVMD_SPEC_30  0x31
#define IVRS_TYPE_IVMD_RANGE_30 0x32
#define IVRS_TYPE_IVMD_RANGE_33 0x33

#define IVHD_FLAG_COHERENT      (1u << 0)
#define IVHD_FLAG_ISOC          (1u << 1)
#define IVHD_FLAG_RESPASS        (1u << 2)
#define IVHD_FLAG_PASS_PW       (1u << 3)
#define IVHD_FLAG_HT_TUNNEL     (1u << 4)
#define IVHD_FLAG_IOAPIC        (1u << 5)
#define IVHD_FLAG_MSI_CAP       (1u << 6)
#define IVHD_FLAG_PPC           (1u << 7)

#define IVHD_EFR_XT             (1ULL << 0)
#define IVHD_EFR_NX             (1ULL << 1)
#define IVHD_EFR_GT             (1ULL << 2)
#define IVHD_EFR_IA             (1ULL << 6)
#define IVHD_EFR_GA             (1ULL << 7)
#define IVHD_EFR_HE             (1ULL << 8)
#define IVHD_EFR_PAS_MAX_MASK   (0xFULL << 9)
#define IVHD_EFR_PAS_MAX_SHIFT  9
#define IVHD_EFR_PN             (1ULL << 13)
#define IVHD_EFR_ATSRE          (1ULL << 14)
#define IVHD_EFR_HATS           (1ULL << 15)
#define IVHD_EFR_GLX            (1ULL << 16)
#define IVHD_EFR_GLX_INT        (1ULL << 17)
#define IVHD_EFR_SMI_FLT        (1ULL << 20)
#define IVHD_EFR_PPR            (1ULL << 22)

typedef struct {
    UINT8  Type;
    UINT8  Flags;
    UINT16 Length;
    UINT16 DeviceId;
    UINT16 CapabilityOffset;
    UINT64 BaseAddress;
    UINT16 PciSegmentGroup;
    UINT16 IommuInfo;
    UINT8  IommuAttributes[4];
    /* For type 0x11: UINT64 EfrRegisterImage; */
    /* For 0x40..:    UINT32 + UINT64 + UINT64, then device entries. */
    /* DeviceEntry[]; */
} ATTRIBUTE(packed) IvhdLegacy;

typedef struct {
    UINT8  Type;
    UINT8  Flags;
    UINT16 Length;
    UINT16 DeviceId;
    UINT16 CapabilityOffset;
    UINT64 BaseAddress;
    UINT16 PciSegmentGroup;
    UINT16 IommuInfo;
    UINT32 IommuAttributes;
    UINT64 EfrRegisterImage;
    UINT64 EfrRegisterImage2;
    /* DeviceEntry[]; */
} ATTRIBUTE(packed) IvhdModern;

typedef struct {
    UINT8  Type;
    UINT8  Flags;
    UINT16 Length;
    UINT16 DeviceId;
    UINT16 AuxiliaryData;
    UINT64 BaseAddress;
    UINT64 MemoryLength;
    UINT16 PciSegmentGroup;
    UINT16 Reserved;
} ATTRIBUTE(packed) Ivmd;

typedef struct {
    SDTHeader Header;
    UINT32    IoVirtualizationInfo;
    UINT8     Reserved[8];
    /* Entries[]; */
} ATTRIBUTE(packed) IVRS;

/* ============================================================================
 * Parsed IOMMU description — what the IOMMU driver actually wants
 *
 * Filled by AcpiParseDmar() / AcpiParseIvrs(), read via AcpiGetIommu().
 * The driver should NOT look at DMAR/IVRS itself: it does not need to
 * know which vendor published the table.
 * ========================================================================== */

typedef enum {
    ACPI_IOMMU_NONE = 0,
    ACPI_IOMMU_INTEL_VTD,
    ACPI_IOMMU_AMD_VI,
} AcpiIommuKind;

#define ACPI_IOMMU_MAX_UNITS   8
#define ACPI_IOMMU_MAX_RMRR    16
#define ACPI_IOMMU_MAX_SCOPES  32

/*
 * One device-scope entry. Mirrors DmarDeviceScope (8 bytes) but is a
 * plain value type, so it can be embedded in AcpiIommuUnit/Region and
 * passed to helpers by value / by pointer without anonymous-struct
 * compatibility problems.
 *
 *   Type      — DMAR_SCOPE_* (1..5)
 *   StartBus  — starting PCI bus number of the scope
 *   Path[2]   — dev:func, packed as (dev << 3) | func, little-endian
 */
typedef struct {
    UINT8 Type;
    UINT8 StartBus;
    UINT8 Path[2];
} AcpiIommuScope;

/* One IOMMU hardware unit (DRHD on Intel, IVHD on AMD). */
typedef struct {
    AcpiIommuKind Kind;
    UINT32        Segment;
    UINT64        MmioPhys;
    UINT64        MmioSize;
    UINT32        Flags;
    UINT32        DeviceId;
    UINT64        Efr;
    UINT64        Efr2;
    UINT8         HostAddressWidth;

    UINT32          ScopeCount;
    AcpiIommuScope  Scopes[ACPI_IOMMU_MAX_SCOPES];

    BOOL          CoversAll;
} AcpiIommuUnit;

/* RMRR / IVMD — regions the device is allowed to DMA without mapping. */
typedef struct {
    UINT32 Segment;
    UINT64 Base;
    UINT64 End;
    UINT16 DeviceId;
    UINT32 ScopeCount;
    AcpiIommuScope Scopes[ACPI_IOMMU_MAX_SCOPES];
} AcpiIommuRegion;

typedef struct {
    AcpiIommuKind   Kind;
    BOOL            Present;
    BOOL            InterruptRemapping;
    BOOL            X2ApicOptOut;       /* DMAR.Flags bit1 */

    UINT32          UnitCount;
    AcpiIommuUnit   Units[ACPI_IOMMU_MAX_UNITS];

    UINT32          RmrrCount;
    AcpiIommuRegion Rmrrs[ACPI_IOMMU_MAX_RMRR];
} AcpiIommuInfo;

/* ============================================================================
 * Acpi global
 * ========================================================================== */

typedef struct {
    UINT32  Count;
    SDTHeader *Tables[ACPI_TABLE_MAX];
} AcpiTableRegistry;