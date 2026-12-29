#pragma once

#include <SysDevice.h>
#include <Types.h>

/* ============================================================================
 * SMBIOS (System Management BIOS) parser
 *
 * SMBIOS provides a standardized way to access system information:
 * vendor, product name, BIOS version, serial numbers, UUID, etc.
 *
 * We use the Limine-provided entry point (physical address), map it
 * via HHDM, and parse the structure table. Strings are extracted by
 * index (1-based) from the string set that follows each structure.
 *
 * Supports both SMBIOS 2.x (32-bit entry point, "_SM_") and
 * SMBIOS 3.x (64-bit entry point, "_SM3_"). Prefers 3.x when available.
 *
 * Public API returns CONST CHAR* pointers into a static buffer.
 * These are valid for the lifetime of the kernel.
 * ============================================================================ */

/* Common structure header */
typedef struct {
    UINT8    Type;
    UINT8    Length;
    UINT16   Handle;
} ATTRIBUTE(packed) SmbiosStructHeader;

/* SMBIOS Type 16: Physical Memory Array */
typedef struct {
    SmbiosStructHeader H;
    UINT8  Location;
    UINT8  Use;
    UINT8  ErrorCorrection;
    UINT32 MaximumCapacity;
    UINT16 ErrorInformationHandle;
    UINT16 NumberOfMemoryDevices;
    UINT64 ExtendedMaximumCapacity;  /* 3.2.0+ */
} ATTRIBUTE(packed) SmbiosType16;

/* SMBIOS Type 17: Memory Device */
typedef struct {
    SmbiosStructHeader H;
    UINT16 PhysicalMemoryArrayHandle;
    UINT16 MemoryErrorInformationHandle;
    UINT16 TotalWidth;
    UINT16 DataWidth;
    UINT16 Size;          /* bit 15: 0=KB, 1=MB; 0x7FFF = use ExtendedSize */
    UINT8  FormFactor;
    UINT8  DeviceSet;
    UINT8  DeviceLocator;
    UINT8  BankLocator;
    UINT8  MemoryType;
    UINT16 TypeDetail;
    UINT16 Speed;
    UINT8  Manufacturer;
    UINT8  SerialNumber;
    UINT8  AssetTag;
    UINT8  PartNumber;
    UINT8  Attributes;    /* bits 0-1: rank */
    UINT32 ExtendedSize;  /* 3.2.0+ */
    UINT16 ConfiguredMemoryClockSpeed;
    UINT16 MinimumVoltage;
    UINT16 MaximumVoltage;
    UINT16 ConfiguredVoltage;
} ATTRIBUTE(packed) SmbiosType17;

#define SMBIOS_MEM_MAX_ARRAYS  4
#define SMBIOS_MEM_MAX_DEVICES 16

typedef struct {
    UINT8  Location;
    UINT8  Use;
    UINT8  ErrorCorrection;
    UINT32 MaximumCapacityKB;
    UINT16 NumberOfDevices;
} SmbiosMemArrayInfo;

typedef struct {
    UINT16 TotalWidth;
    UINT16 DataWidth;
    UINT32 SizeMB;
    UINT8  FormFactor;
    UINT8  MemoryType;
    UINT16 TypeDetail;
    UINT16 SpeedMHz;
    CHAR   DeviceLocator[32];
    CHAR   BankLocator[32];
    CHAR   Manufacturer[32];
    CHAR   PartNumber[32];
    CHAR   SerialNumber[32];
    UINT8  Rank;
    UINT16 ConfiguredSpeedMHz;
    UINT16 MinVoltage;
    UINT16 MaxVoltage;
    UINT16 ConfiguredVoltage;
} SmbiosMemDeviceInfo;

typedef struct {
    UINT32 ArrayCount;
    UINT32 DeviceCount;
    SmbiosMemArrayInfo Arrays[SMBIOS_MEM_MAX_ARRAYS];
    SmbiosMemDeviceInfo  Devices[SMBIOS_MEM_MAX_DEVICES];
} SmbiosMemInfo;

/* Parsed system information */
typedef struct {
    /* Type 0: BIOS */
    CHAR BiosVendor[64];
    CHAR BiosVersion[64];
    CHAR BiosReleaseDate[32];

    /* Type 1: System */
    CHAR SysVendor[64];
    CHAR SysProductName[64];
    CHAR SysVersion[64];
    CHAR SysSerial[64];
    CHAR SysUuid[40];

    /* Type 2: Baseboard */
    CHAR BoardVendor[64];
    CHAR BoardName[64];
    CHAR BoardVersion[64];
    CHAR BoardSerial[64];

    /* Type 3: Chassis */
    CHAR ChassisVendor[64];
    CHAR ChassisType[32];

    /* Memory information (Type 16 + 17) */
    SmbiosMemInfo MemInfo;

    /* Metadata */
    UINT8 SmbiosMajor;
    UINT8 SmbiosMinor;
    UINT32 StructureCount;
    BOOL Valid;
} SmbiosInfo;

/* ============================================================================
 * Lifecycle
 * ============================================================================ */

/* Parse SMBIOS tables. Call once, after Limine init.
 * Safe to call multiple times (idempotent). */
INT SmbiosInit(VOID);

/* Is SMBIOS available and parsed? */
BOOL SmbiosIsAvailable(VOID);

/* Get the full parsed info (read-only). */
CONST SmbiosInfo *SmbiosGetInfo(VOID);

/* ============================================================================
 * Convenience getters
 *
 * All return CONST CHAR* to static buffers. Never NULL — returns ""
 * if the field is not available.
 * ============================================================================ */
CONST CHAR *SmbiosGetSysVendor(VOID);
CONST CHAR *SmbiosGetProductName(VOID);
CONST CHAR *SmbiosGetSysVersion(VOID);
CONST CHAR *SmbiosGetSysSerial(VOID);
CONST CHAR *SmbiosGetSysUuid(VOID);

CONST CHAR *SmbiosGetBiosVendor(VOID);
CONST CHAR *SmbiosGetBiosVersion(VOID);
CONST CHAR *SmbiosGetBiosReleaseDate(VOID);

CONST CHAR *SmbiosGetBoardVendor(VOID);
CONST CHAR *SmbiosGetBoardName(VOID);
CONST CHAR *SmbiosGetBoardVersion(VOID);

CONST CHAR *SmbiosGetChassisVendor(VOID);
CONST CHAR *SmbiosGetChassisType(VOID);

INT SmbiosGetMemInfo(SmbiosMemInfo *Out);

/* ============================================================================
 * Matching helpers (for quirks / drivers)
 *
 * Case-insensitive substring match. Returns TRUE if the SMBIOS field
 * contains the given pattern. Useful for "does this look like an IRU
 * EC10IS2?" checks without hardcoding exact strings.
 * ============================================================================ */
BOOL SmbiosSysVendorContains(CONST CHAR *Substr);
BOOL SmbiosProductNameContains(CONST CHAR *Substr);
BOOL SmbiosBoardNameContains(CONST CHAR *Substr);

/* ============================================================================
 * SysDevice + diagnostics
 * ============================================================================ */
SysDevice *SmbiosGetSysDevice(VOID);
VOID SmbiosDump(VOID);