#include <Limine/LimineParse.h>
#include <Drivers/Smbios.h>
#include <Mem/Paging.h>
#include <Io/StdWarn.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <KDriver.h>
#include <Return.h>

/* ============================================================================
 * SMBIOS on-wire structures (per DMTF specification)
 * ============================================================================ */

/* 32-bit entry point signature: "_SM_" */
typedef struct {
    CHAR     Anchor[4];           /* "_SM_" */
    UINT8    Checksum;
    UINT8    Length;              /* 0x1F for 2.1+ */
    UINT8    MajorVersion;
    UINT8    MinorVersion;
    UINT16   MaxStructSize;
    UINT8    Revision;
    UINT8    FormattedArea[5];
    CHAR     IntermediateAnchor[5]; /* "_DMI_" */
    UINT8    IntermediateChecksum;
    UINT16   TableLength;
    UINT32   TableAddress;        /* physical */
    UINT16   NumStructures;
    UINT8    BcdRevision;
} ATTRIBUTE(packed) Smbios32Entry;

/* 64-bit entry point signature: "_SM3_" */
typedef struct {
    CHAR     Anchor[5];           /* "_SM3_" */
    UINT8    Checksum;
    UINT8    Length;              /* 0x18 */
    UINT8    MajorVersion;
    UINT8    MinorVersion;
    UINT8    DocRev;
    UINT8    Revision;
    UINT8    Reserved;
    UINT32   TableMaxSize;
    UINT64   TableAddress;        /* physical */
} ATTRIBUTE(packed) Smbios64Entry;

/* Type 0: BIOS Information */
typedef struct {
    SmbiosStructHeader H;
    UINT8    Vendor;              /* string index */
    UINT8    BiosVersion;         /* string index */
    UINT16   StartAddrSegment;
    UINT8    ReleaseDate;         /* string index */
    UINT8    RomSize;
    UINT64   Characteristics;
    /* ... extension bytes follow, but we only need the first 3 strings */
} ATTRIBUTE(packed) SmbiosType0;

/* Type 1: System Information */
typedef struct {
    SmbiosStructHeader H;
    UINT8    Manufacturer;        /* string index */
    UINT8    ProductName;         /* string index */
    UINT8    Version;             /* string index */
    UINT8    SerialNumber;        /* string index */
    UINT8    Uuid[16];
    UINT8    WakeUpType;
    UINT8    SkuNumber;           /* string index (2.7+) */
    UINT8    Family;              /* string index (2.4+) */
} ATTRIBUTE(packed) SmbiosType1;

/* Type 2: Baseboard Information */
typedef struct {
    SmbiosStructHeader H;
    UINT8    Manufacturer;
    UINT8    Product;
    UINT8    Version;
    UINT8    SerialNumber;
    /* ... more fields follow */
} ATTRIBUTE(packed) SmbiosType2;

/* Type 3: Chassis */
typedef struct {
    SmbiosStructHeader H;
    UINT8    Manufacturer;
    UINT8    Type;                /* chassis type (byte, not string) */
    UINT8    Version;
    UINT8    SerialNumber;
    /* ... */
} ATTRIBUTE(packed) SmbiosType3;

/* ============================================================================
 * Chassis type names (per SMBIOS spec)
 * ============================================================================ */
STATIC CONST CHAR *GChassisTypeNames[] = {
    [0x01] = "Other",
    [0x02] = "Unknown",
    [0x03] = "Desktop",
    [0x04] = "Low Profile Desktop",
    [0x05] = "Pizza Box",
    [0x06] = "Mini Tower",
    [0x07] = "Tower",
    [0x08] = "Portable",
    [0x09] = "Laptop",
    [0x0A] = "Notebook",
    [0x0B] = "Hand Held",
    [0x0C] = "Docking Station",
    [0x0D] = "All-in-One",
    [0x0E] = "Sub-Notebook",
    [0x0F] = "Space-saving",
    [0x10] = "Lunch Box",
    [0x11] = "Main Server",
    [0x12] = "Expansion",
    [0x13] = "Sub-Chassis",
    [0x14] = "Bus Expansion",
    [0x15] = "Peripheral",
    [0x16] = "RAID",
    [0x17] = "Rack Mount",
    [0x18] = "Sealed-case PC",
    [0x19] = "Multi-system",
    [0x1A] = "Compact PCI",
    [0x1B] = "Advanced TCA",
    [0x1C] = "Blade",
    [0x1D] = "Blade Enclosure",
    [0x1E] = "Tablet",
    [0x1F] = "Convertible",
    [0x20] = "Detachable",
    [0x21] = "IoT Gateway",
    [0x22] = "Embedded PC",
    [0x23] = "Mini PC",
    [0x24] = "Stick PC",
};
#define CHASSIS_TYPE_COUNT (sizeof(GChassisTypeNames) / sizeof(GChassisTypeNames[0]))

/* ============================================================================
 * Global state
 * ============================================================================ */
STATIC SmbiosInfo GInfo;
STATIC BOOL       GInitialized = FALSE;
STATIC VOID      *GTableVirt   = NULLPTR;   /* HHDM pointer to structure table */
STATIC UINT32     GTableLen    = 0;
STATIC SysDevice *GSysDev      = NULLPTR;

STATIC VOID SmbiosParseType16(CONST UINT8 *Start, UINT32 FormattedLen);
STATIC VOID SmbiosParseType17(CONST UINT8 *Start, UINT32 FormattedLen);

/* ============================================================================
 * String extraction
 *
 * After the formatted part of a structure, strings are stored as
 * consecutive NUL-terminated ASCII strings. The end of the string set
 * is marked by an empty string (two consecutive NUL bytes).
 *
 * String indices are 1-based: index 0 means "no string", index 1 is
 * the first string, etc.
 * ============================================================================ */
STATIC CONST CHAR *SmbiosGetString(CONST UINT8 *StructStart,
                                   UINT32 StructLen,
                                   UINT8 Index) {
    if (Index == 0) return "";
    if (StructLen < 4) return "";

    /* Strings start right after the formatted part */
    CONST UINT8 *P = StructStart + StructLen;
    CONST UINT8 *End = GTableVirt ? (CONST UINT8 *)GTableVirt + GTableLen
                                  : StructStart + StructLen + 1024;

    UINT8 Cur = 1;
    while (P < End) {
        if (*P == 0) {
            /* Empty string — either end of set, or separator between
             * structures when there are no strings at all. */
            if (Cur == Index) return "";
            break;
        }
        if (Cur == Index) return (CONST CHAR *)P;
        /* Skip to next string */
        while (P < End && *P != 0) P++;
        P++;
        Cur++;
    }
    return "";
}

/* Compute the total length of a structure including its string set.
 * Returns offset to the next structure. */
STATIC UINT32 SmbiosStructTotalLen(CONST UINT8 *Start, CONST UINT8 *End) {
    if (Start >= End) return 0;
    CONST SmbiosStructHeader *H = (CONST SmbiosStructHeader *)Start;
    if (H->Length < 4) return 0;
    if (Start + H->Length > End) return 0;

    /* Skip past formatted area */
    CONST UINT8 *P = Start + H->Length;

    /* If the formatted area ends exactly at the table end, no strings */
    if (P >= End) return H->Length;

    /* If there are no strings, the area ends with two NUL bytes */
    if (P[0] == 0 && (P + 1 < End && P[1] == 0)) {
        return H->Length + 2;
    }
    if (P[0] == 0) {
        /* Single NUL = no strings, but only one byte before next struct.
         * SMBIOS spec: if no strings, end with two NULs; some BIOSes
         * use one. Accept both. */
        return H->Length + 1;
    }

    /* Skip strings until we find the terminating empty string */
    while (P < End) {
        if (*P == 0) {
            P++;
            if (P < End && *P == 0) {
                P++;
                break;
            }
            /* Single NUL between strings — continue */
            continue;
        }
        P++;
    }
    return (UINT32)(P - Start);
}

/* ============================================================================
 * UUID formatting
 * ============================================================================ */
STATIC VOID FormatUuid(CONST UINT8 Uuid[16], CHAR *Out, UINT32 OutSize) {
    if (OutSize < 37) { Out[0] = '\0'; return; }

    /* Check for all zeros or all FFs */
    BOOL AllZero = TRUE, AllFF = TRUE;
    for (INT I = 0; I < 16; I++) {
        if (Uuid[I] != 0) AllZero = FALSE;
        if (Uuid[I] != 0xFF) AllFF = FALSE;
    }
    if (AllZero || AllFF) {
        StrCpy(Out, "not-settable");
        return;
    }

    /* SMBIOS 2.6+: first three fields are little-endian per RFC 4122 */
    SnPrintf(Out, OutSize,
        "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
        Uuid[3], Uuid[2], Uuid[1], Uuid[0],
        Uuid[5], Uuid[4],
        Uuid[7], Uuid[6],
        Uuid[8], Uuid[9],
        Uuid[10], Uuid[11], Uuid[12], Uuid[13], Uuid[14], Uuid[15]);
}

/* ============================================================================
 * Checksum validation
 * ============================================================================ */
STATIC BOOL ValidateChecksum(CONST UINT8 *Data, UINT32 Len) {
    UINT8 Sum = 0;
    for (UINT32 I = 0; I < Len; I++) Sum += Data[I];
    return Sum == 0;
}

/* ============================================================================
 * Entry point detection
 * ============================================================================ */
STATIC BOOL SmbiosFindTable(VOID **OutTableVirt, UINT32 *OutTableLen,
                            UINT8 *OutMajor, UINT8 *OutMinor) {
    /* 1. Trying 64-bit entry point (SMBIOS 3.x) */
    VOID *Ep64Raw = LimineGetSmbios64();
    if (Ep64Raw) {
        Smbios64Entry *Ep = (Smbios64Entry *)Ep64Raw;

        UINT64 EpAddr = (UINT64)(UINTPTR)Ep;
        if (EpAddr < 0xFFFF800000000000ULL) {
            StdWarnPrintf("smbios: entry_64 looks physical (0x%llX), "
                          "applying PhysToVirt\n", EpAddr);
            Ep = (Smbios64Entry *)PhysToVirt(EpAddr);
        }

        if (Ep &&
            MemCmp(Ep->Anchor, "_SM3_", 5) == 0 &&
            Ep->Length >= 0x18 &&
            ValidateChecksum((CONST UINT8 *)Ep, Ep->Length) &&
            Ep->TableAddress != 0) {

            UINT32 TableLen = Ep->TableMaxSize;
            if (TableLen == 0 || TableLen > 0x100000) {
                StdWarnPrintf("smbios: suspicious TableMaxSize %u, "
                              "clamping to 0x10000\n", TableLen);
                TableLen = 0x10000;
            }

            *OutTableVirt = (VOID *)PhysToVirt(Ep->TableAddress);
            *OutTableLen  = TableLen;
            *OutMajor     = Ep->MajorVersion;
            *OutMinor     = Ep->MinorVersion;
            StdOutPrintf("smbios: 64-bit entry v%u.%u at %p, "
                         "table phys=0x%llX, %u bytes\n",
                         Ep->MajorVersion, Ep->MinorVersion,
                         Ep64Raw, Ep->TableAddress, TableLen);
            return TRUE;
        }
    }

    /* 2. Fallback: 32-bit entry point (SMBIOS 2.x) */
    VOID *Ep32Raw = LimineGetSmbios32();
    if (Ep32Raw) {
        Smbios32Entry *Ep = (Smbios32Entry *)Ep32Raw;

        UINT64 EpAddr = (UINT64)(UINTPTR)Ep;
        if (EpAddr < 0xFFFF800000000000ULL) {
            Ep = (Smbios32Entry *)PhysToVirt(EpAddr);
        }

        if (Ep &&
            MemCmp(Ep->Anchor, "_SM_", 4) == 0 &&
            Ep->Length >= 0x1F &&
            ValidateChecksum((CONST UINT8 *)Ep, Ep->Length) &&
            MemCmp(Ep->IntermediateAnchor, "_DMI_", 5) == 0 &&
            ValidateChecksum((CONST UINT8 *)Ep + 0x10, 0x0F) &&
            Ep->TableAddress != 0) {

            *OutTableVirt = (VOID *)PhysToVirt((UINT64)Ep->TableAddress);
            *OutTableLen  = Ep->TableLength;
            *OutMajor     = Ep->MajorVersion;
            *OutMinor     = Ep->MinorVersion;
            StdOutPrintf("smbios: 32-bit entry v%u.%u at %p, "
                         "table phys=0x%X, %u bytes, %u structures\n",
                         Ep->MajorVersion, Ep->MinorVersion,
                         Ep32Raw, Ep->TableAddress,
                         Ep->TableLength, Ep->NumStructures);
            return TRUE;
        }
    }

    return FALSE;
}

/* ============================================================================
 * Structure parser — extract fields we care about
 * ============================================================================ */
STATIC VOID SmbiosParseType0(CONST UINT8 *Start, UINT32 FormattedLen) {
    if (FormattedLen < 5) return;
    CONST SmbiosType0 *T = (CONST SmbiosType0 *)Start;
    StrnCpy(GInfo.BiosVendor, SmbiosGetString(Start, T->H.Length, T->Vendor),
            sizeof(GInfo.BiosVendor) - 1);
    StrnCpy(GInfo.BiosVersion, SmbiosGetString(Start, T->H.Length, T->BiosVersion),
            sizeof(GInfo.BiosVersion) - 1);
    if (FormattedLen >= 8) {
        StrnCpy(GInfo.BiosReleaseDate,
                SmbiosGetString(Start, T->H.Length, T->ReleaseDate),
                sizeof(GInfo.BiosReleaseDate) - 1);
    }
}

STATIC VOID SmbiosParseType1(CONST UINT8 *Start, UINT32 FormattedLen) {
    if (FormattedLen < 7) return;
    CONST SmbiosType1 *T = (CONST SmbiosType1 *)Start;
    StrnCpy(GInfo.SysVendor,
            SmbiosGetString(Start, T->H.Length, T->Manufacturer),
            sizeof(GInfo.SysVendor) - 1);
    StrnCpy(GInfo.SysProductName,
            SmbiosGetString(Start, T->H.Length, T->ProductName),
            sizeof(GInfo.SysProductName) - 1);
    if (FormattedLen >= 8) {
        StrnCpy(GInfo.SysVersion,
                SmbiosGetString(Start, T->H.Length, T->Version),
                sizeof(GInfo.SysVersion) - 1);
    }
    if (FormattedLen >= 9) {
        StrnCpy(GInfo.SysSerial,
                SmbiosGetString(Start, T->H.Length, T->SerialNumber),
                sizeof(GInfo.SysSerial) - 1);
    }
    /* UUID at offset 19..34 (if present) */
    if (FormattedLen >= 27) {
        FormatUuid(T->Uuid, GInfo.SysUuid, sizeof(GInfo.SysUuid));
    }
}

STATIC VOID SmbiosParseType2(CONST UINT8 *Start, UINT32 FormattedLen) {
    if (FormattedLen < 7) return;
    CONST SmbiosType2 *T = (CONST SmbiosType2 *)Start;
    StrnCpy(GInfo.BoardVendor,
            SmbiosGetString(Start, T->H.Length, T->Manufacturer),
            sizeof(GInfo.BoardVendor) - 1);
    StrnCpy(GInfo.BoardName,
            SmbiosGetString(Start, T->H.Length, T->Product),
            sizeof(GInfo.BoardName) - 1);
    if (FormattedLen >= 8) {
        StrnCpy(GInfo.BoardVersion,
                SmbiosGetString(Start, T->H.Length, T->Version),
                sizeof(GInfo.BoardVersion) - 1);
    }
    if (FormattedLen >= 9) {
        StrnCpy(GInfo.BoardSerial,
                SmbiosGetString(Start, T->H.Length, T->SerialNumber),
                sizeof(GInfo.BoardSerial) - 1);
    }
}

STATIC VOID SmbiosParseType3(CONST UINT8 *Start, UINT32 FormattedLen) {
    if (FormattedLen < 5) return;
    CONST SmbiosType3 *T = (CONST SmbiosType3 *)Start;
    StrnCpy(GInfo.ChassisVendor,
            SmbiosGetString(Start, T->H.Length, T->Manufacturer),
            sizeof(GInfo.ChassisVendor) - 1);
    UINT8 TypeByte = T->Type & 0x7F;   /* lower 7 bits = type */
    if (TypeByte < CHASSIS_TYPE_COUNT && GChassisTypeNames[TypeByte]) {
        StrnCpy(GInfo.ChassisType, GChassisTypeNames[TypeByte],
                sizeof(GInfo.ChassisType) - 1);
    } else {
        SnPrintf(GInfo.ChassisType, sizeof(GInfo.ChassisType),
                 "type 0x%02X", TypeByte);
    }
}

/* ============================================================================
 * Main init
 * ============================================================================ */
INT SmbiosInit(VOID) {
    if (GInitialized) RETURN(SUCCESS);

    MemSet(&GInfo, 0, sizeof(GInfo));

    if (!LimineSmbiosAvailable()) {
        StdWarnPrintf("smbios: not available (Limine did not provide it)\n");
        GInitialized = TRUE;
        RETURN(NOT_FOUND);
    }

    VOID *Table = NULLPTR;
    UINT32 TableLen = 0;
    UINT8 Major = 0, Minor = 0;

    if (!SmbiosFindTable(&Table, &TableLen, &Major, &Minor)) {
        StdWarnPrintf("smbios: entry point validation failed\n");
        GInitialized = TRUE;
        RETURN(DEVICE_ERROR);
    }

    GTableVirt = Table;
    GTableLen  = TableLen;
    GInfo.SmbiosMajor = Major;
    GInfo.SmbiosMinor = Minor;

    /* Walk the structure table */
    CONST UINT8 *P   = (CONST UINT8 *)Table;
    CONST UINT8 *End = P + TableLen;
    UINT32 Count = 0;

    while (P + 4 <= End) {
        CONST SmbiosStructHeader *H = (CONST SmbiosStructHeader *)P;
        if (H->Length < 4) break;
        if (P + H->Length > End) break;

        switch (H->Type) {
        case 0:  SmbiosParseType0(P, H->Length); break;
        case 1:  SmbiosParseType1(P, H->Length); break;
        case 2:  SmbiosParseType2(P, H->Length); break;
        case 3:  SmbiosParseType3(P, H->Length); break;
	case 16: SmbiosParseType16(P, H->Length); break;
	case 17: SmbiosParseType17(P, H->Length); break;
        case 127: /* End-of-table marker */
            goto done;
        default:
            break;
        }

        UINT32 TotalLen = SmbiosStructTotalLen(P, End);
        if (TotalLen == 0) break;
        P += TotalLen;
        Count++;
    }
done:

    GInfo.StructureCount = Count;
    GInfo.Valid = TRUE;
    GInitialized = TRUE;

    StdOutPrintf("smbios: parsed %u structures\n", Count);
    StdOutPrintf("smbios: system = '%s' '%s'\n",
                 GInfo.SysVendor[0] ? GInfo.SysVendor : "?",
                 GInfo.SysProductName[0] ? GInfo.SysProductName : "?");
    StdOutPrintf("smbios: board  = '%s' '%s'\n",
                 GInfo.BoardVendor[0] ? GInfo.BoardVendor : "?",
                 GInfo.BoardName[0] ? GInfo.BoardName : "?");

    /* Register KDriver + SysDevice */
    KDriverRegister(KDriverGenerateStruct("SMBIOS", DCL2, TRUE, &GInfo, NULLPTR));
    SmbiosGetSysDevice();

    RETURN(SUCCESS);
}

/* ============================================================================
 * Public getters
 * ============================================================================ */
BOOL SmbiosIsAvailable(VOID) { return GInitialized && GInfo.Valid; }
CONST SmbiosInfo *SmbiosGetInfo(VOID) { return &GInfo; }

CONST CHAR *SmbiosGetSysVendor(VOID)      { return GInfo.SysVendor; }
CONST CHAR *SmbiosGetProductName(VOID)    { return GInfo.SysProductName; }
CONST CHAR *SmbiosGetSysVersion(VOID)     { return GInfo.SysVersion; }
CONST CHAR *SmbiosGetSysSerial(VOID)      { return GInfo.SysSerial; }
CONST CHAR *SmbiosGetSysUuid(VOID)        { return GInfo.SysUuid; }

CONST CHAR *SmbiosGetBiosVendor(VOID)     { return GInfo.BiosVendor; }
CONST CHAR *SmbiosGetBiosVersion(VOID)    { return GInfo.BiosVersion; }
CONST CHAR *SmbiosGetBiosReleaseDate(VOID){ return GInfo.BiosReleaseDate; }

CONST CHAR *SmbiosGetBoardVendor(VOID)    { return GInfo.BoardVendor; }
CONST CHAR *SmbiosGetBoardName(VOID)      { return GInfo.BoardName; }
CONST CHAR *SmbiosGetBoardVersion(VOID)   { return GInfo.BoardVersion; }

CONST CHAR *SmbiosGetChassisVendor(VOID)  { return GInfo.ChassisVendor; }
CONST CHAR *SmbiosGetChassisType(VOID)    { return GInfo.ChassisType; }

/* ============================================================================
 * Matching helpers
 * ============================================================================ */
BOOL SmbiosSysVendorContains(CONST CHAR *Substr) {
    if (!Substr || !GInfo.Valid) return FALSE;
    return StrStr(GInfo.SysVendor, Substr) != NULLPTR ||
           StrStr(GInfo.SysProductName, Substr) != NULLPTR;
}

BOOL SmbiosProductNameContains(CONST CHAR *Substr) {
    if (!Substr || !GInfo.Valid) return FALSE;
    return StrStr(GInfo.SysProductName, Substr) != NULLPTR;
}

BOOL SmbiosBoardNameContains(CONST CHAR *Substr) {
    if (!Substr || !GInfo.Valid) return FALSE;
    return StrStr(GInfo.BoardName, Substr) != NULLPTR;
}

STATIC VOID SmbiosParseType16(CONST UINT8 *Start, UINT32 FormattedLen) {
    if (FormattedLen < 15) return;
    CONST SmbiosType16 *T = (CONST SmbiosType16 *)Start;
    if (GInfo.MemInfo.ArrayCount >= SMBIOS_MEM_MAX_ARRAYS) return;
    
    SmbiosMemArrayInfo *A = &GInfo.MemInfo.Arrays[GInfo.MemInfo.ArrayCount++];
    A->Location = T->Location;
    A->Use = T->Use;
    A->ErrorCorrection = T->ErrorCorrection;
    A->NumberOfDevices = T->NumberOfMemoryDevices;
    
    if (T->MaximumCapacity == 0xFFFFFFFF && FormattedLen >= 23) {
        A->MaximumCapacityKB = (UINT32)(T->ExtendedMaximumCapacity & 0xFFFFFFFF);
    } else {
        A->MaximumCapacityKB = T->MaximumCapacity;
    }
}

STATIC VOID SmbiosParseType17(CONST UINT8 *Start, UINT32 FormattedLen) {
    if (FormattedLen < 40) return;
    CONST SmbiosType17 *T = (CONST SmbiosType17 *)Start;
    if (GInfo.MemInfo.DeviceCount >= SMBIOS_MEM_MAX_DEVICES) return;
    
    SmbiosMemDeviceInfo *D = &GInfo.MemInfo.Devices[GInfo.MemInfo.DeviceCount++];
    D->TotalWidth = T->TotalWidth;
    D->DataWidth = T->DataWidth;
    
    if (T->Size == 0x7FFF) {
        if (FormattedLen >= 40) {  // ExtendedSize есть только в 3.2+
            D->SizeMB = T->ExtendedSize & 0x7FFFFFFF;
        } else {
            D->SizeMB = 0;
        }
    } else if (T->Size & 0x8000) {
        D->SizeMB = (UINT32)(T->Size & 0x7FFF);
    } else {
        D->SizeMB = (UINT32)((T->Size & 0x7FFF) / 1024);
    }
    
    D->FormFactor = T->FormFactor;
    D->MemoryType = T->MemoryType;
    D->TypeDetail = T->TypeDetail;
    D->SpeedMHz = T->Speed;
    D->Rank = (T->Attributes & 0x03) + 1;  // ← FIX: Rank = (bits 0-1) + 1
    D->ConfiguredSpeedMHz = T->ConfiguredMemoryClockSpeed;
    D->MinVoltage = T->MinimumVoltage;
    D->MaxVoltage = T->MaximumVoltage;
    D->ConfiguredVoltage = T->ConfiguredVoltage;
    
    StrnCpy(D->DeviceLocator, SmbiosGetString(Start, T->H.Length, T->DeviceLocator), 31);
    StrnCpy(D->BankLocator, SmbiosGetString(Start, T->H.Length, T->BankLocator), 31);
    StrnCpy(D->Manufacturer, SmbiosGetString(Start, T->H.Length, T->Manufacturer), 31);
    StrnCpy(D->PartNumber, SmbiosGetString(Start, T->H.Length, T->PartNumber), 31);
    StrnCpy(D->SerialNumber, SmbiosGetString(Start, T->H.Length, T->SerialNumber), 31);
}

INT SmbiosGetMemInfo(SmbiosMemInfo *Out) {
    if (!Out || !GInfo.Valid) return NOT_READY;
    *Out = GInfo.MemInfo;
    return SUCCESS;
}

/* ============================================================================
 * SysDevice
 * ============================================================================ */
SysDevice *SmbiosGetSysDevice(VOID) {
    if (GSysDev) return GSysDev;
    if (!GInfo.Valid) return NULLPTR;

    SysDevice *Parent = SysDeviceGetRoot();
    if (!Parent) return NULLPTR;

    GSysDev = SysDeviceCreate(Parent, "SMBIOS",
                              "System Management BIOS",
                              SYSDEV_TYPE_BUS);
    if (!GSysDev) return NULLPTR;

    SysDeviceSetProp(GSysDev, "version",
        GInfo.SmbiosMajor ? "3.x" : "2.x");
    SysDeviceSetPropU32(GSysDev, "major", GInfo.SmbiosMajor);
    SysDeviceSetPropU32(GSysDev, "minor", GInfo.SmbiosMinor);
    SysDeviceSetPropU32(GSysDev, "structures", GInfo.StructureCount);

    if (GInfo.SysVendor[0])
        SysDeviceSetProp(GSysDev, "sys_vendor", GInfo.SysVendor);
    if (GInfo.SysProductName[0])
        SysDeviceSetProp(GSysDev, "sys_product", GInfo.SysProductName);
    if (GInfo.SysVersion[0])
        SysDeviceSetProp(GSysDev, "sys_version", GInfo.SysVersion);
    if (GInfo.SysSerial[0])
        SysDeviceSetProp(GSysDev, "sys_serial", GInfo.SysSerial);
    if (GInfo.SysUuid[0])
        SysDeviceSetProp(GSysDev, "sys_uuid", GInfo.SysUuid);

    if (GInfo.BoardVendor[0])
        SysDeviceSetProp(GSysDev, "board_vendor", GInfo.BoardVendor);
    if (GInfo.BoardName[0])
        SysDeviceSetProp(GSysDev, "board_name", GInfo.BoardName);

    if (GInfo.BiosVendor[0])
        SysDeviceSetProp(GSysDev, "bios_vendor", GInfo.BiosVendor);
    if (GInfo.BiosVersion[0])
        SysDeviceSetProp(GSysDev, "bios_version", GInfo.BiosVersion);

    if (GInfo.ChassisVendor[0])
        SysDeviceSetProp(GSysDev, "chassis_vendor", GInfo.ChassisVendor);
    if (GInfo.ChassisType[0])
        SysDeviceSetProp(GSysDev, "chassis_type", GInfo.ChassisType);

    KDriver *Drv = KDriverFindByName("SMBIOS");
    if (Drv) SysDeviceBindDriver(GSysDev, Drv);
    else     SysDeviceSetState(GSysDev, SYSDEV_STATE_ENABLED);

    return GSysDev;
}

/* ============================================================================
 * Diagnostics
 * ============================================================================ */
VOID SmbiosDump(VOID) {
    if (!GInfo.Valid) {
        StdOutPrintf("smbios: not available\n");
        return;
    }
    StdOutPrintf("\n=== SMBIOS v%u.%u (%u structures) ===\n",
                 GInfo.SmbiosMajor, GInfo.SmbiosMinor,
                 GInfo.StructureCount);
    StdOutPrintf("  BIOS:\n");
    StdOutPrintf("    vendor:       %s\n", GInfo.BiosVendor);
    StdOutPrintf("    version:      %s\n", GInfo.BiosVersion);
    StdOutPrintf("    release date: %s\n", GInfo.BiosReleaseDate);
    StdOutPrintf("  System:\n");
    StdOutPrintf("    vendor:       %s\n", GInfo.SysVendor);
    StdOutPrintf("    product:      %s\n", GInfo.SysProductName);
    StdOutPrintf("    version:      %s\n", GInfo.SysVersion);
    StdOutPrintf("    serial:       %s\n", GInfo.SysSerial);
    StdOutPrintf("    UUID:         %s\n", GInfo.SysUuid);
    StdOutPrintf("  Baseboard:\n");
    StdOutPrintf("    vendor:       %s\n", GInfo.BoardVendor);
    StdOutPrintf("    name:         %s\n", GInfo.BoardName);
    StdOutPrintf("    version:      %s\n", GInfo.BoardVersion);
    StdOutPrintf("    serial:       %s\n", GInfo.BoardSerial);
    StdOutPrintf("  Chassis:\n");
    StdOutPrintf("    vendor:       %s\n", GInfo.ChassisVendor);
    StdOutPrintf("    type:         %s\n", GInfo.ChassisType);
    StdOutPrintf("\n");
}