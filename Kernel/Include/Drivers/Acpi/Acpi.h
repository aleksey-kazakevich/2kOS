#pragma once

#include <Drivers/Acpi/AcpiTables.h>
#include <SysDevice.h>
#include <Types.h>

typedef struct {
    UINT32        AcpiProcessorUid;
    UINT32        ApicId;
    BOOL          Enabled;
    BOOL          X2Apic;
} AcpiProcessor;

typedef struct {
    UINT32 Address;
    UINT32 GsiBase;
    UINT32 Id;
    UINT32 Version;
    UINT32 MaxRedir;
} AcpiIoApic;

typedef struct {
    UINT8  Bus;
    UINT8  Source;
    UINT32 Gsi;
    UINT16 Flags;
} AcpiIntOverride;

typedef struct {
    UINT32 LocalApicAddress;
    BOOL   UsesX2Apic;

    UINT32 ProcessorCount;
    AcpiProcessor Processors[64];

    UINT32 IoApicCount;
    AcpiIoApic IoApics[16];

    UINT32 IntOverrideCount;
    AcpiIntOverride IntOverrides[16];
} AcpiApicInfo;

typedef struct {
    /* Root tables. */
    RSDPV2  *Rsdp;
    RSDT    *Rsdt;
    XSDT    *Xsdt;

    /* Typed pointers for the tables the kernel uses directly. */
    FADT    *Fadt;
    MADT    *Madt;
    HPET    *Hpet;
    MCFG    *Mcfg;
    SDTHeader *Dsdt;
    SDTHeader *Ssdts[16];
    INT SsdtCount;

    /* Every table discovered via XSDT/RSDT. */
    AcpiTableRegistry Registry;

    /* Parsed I/O virtualization description (DMAR or IVRS). */
    AcpiIommuInfo Iommu;

    /* State. */
    BOOL     UseXsdt;
    UINT32   ApicBusFreq;
    AcpiApicInfo Apic;
} Acpi;

/* ============================================================================
 * Public API
 * ========================================================================== */

INT  AcpiInit(UINT64 RsdpAddr);
INT  InitAcpiAndApic(VOID);

Acpi *AcpiGet(VOID);

/*
 * Find a table by 4-char signature. Returns the first match that
 * passes checksum, or NULLPTR. Signature must be exactly 4 bytes
 * (not NUL-terminated). Example: AcpiFindTable(ACPI_SIG_DMAR).
 *
 * Lookup order: registry first, then raw XSDT/RSDT walk. This means
 * tables beyond ACPI_TABLE_MAX are still reachable.
 */
SDTHeader *AcpiFindTable(CONST CHAR *Signature);
SDTHeader *AcpiFindTableWithIndex(CONST CHAR *Signature, INT Index);

/*
 * Enumerate the registry (in XSDT/RSDT order, duplicates removed).
 * AcpiGetTableCount() may be less than ACPI_TABLE_MAX.
 */
UINT32 AcpiGetTableCount(VOID);
SDTHeader *AcpiGetTable(UINT32 Index);

/* Human-readable signature of a table, in a static buffer. */
CONST CHAR *AcpiTableSignature(SDTHeader *Table);

UINT8 AcpiChecksum(VOID *Table, UINT32 Length);

/* APIC helpers. */
AcpiApicInfo *AcpiGetApicInfo(VOID);
UINT32 AcpiGetLocalApicAddr(VOID);
UINT32 AcpiGetProcessorCount(VOID);
CONST AcpiProcessor *AcpiGetProcessor(UINT32 Index);
UINT32 AcpiGetIoApicCount(VOID);
CONST AcpiIoApic *AcpiGetIoApic(UINT32 Index);
UINT32 AcpiGetOverrideCount(VOID);
CONST AcpiIntOverride *AcpiGetOverride(UINT32 Index);
INT AcpiGetOverrideForSource(UINT8 Source, AcpiIntOverride *Out);

/* I/O virtualization (DMAR / IVRS). */
CONST AcpiIommuInfo *AcpiGetIommu(VOID);

/* Power management. */
VOID AcpiReboot(VOID);
VOID AcpiShutdown(VOID);
BOOL AcpiSleep(UINT8 SleepState);

/* SysDevice. */
SysDevice *AcpiGetSysDevice(VOID);
SysDevice *AcpiRegisterSysDevices(VOID);

/* Diagnostics: dump every table in the registry to stdout. */
VOID AcpiDumpTables(VOID);