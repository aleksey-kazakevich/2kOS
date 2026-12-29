#include <Drivers/Smbios.h>
#include <Mem/Allocator.h>
#include <Drivers/Ec.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Return.h>

/* ============================================================================
 * Backend registry
 * ============================================================================ */
#define EC_MAX_BACKENDS 8

STATIC CONST EcBackend *GBackends[EC_MAX_BACKENDS];
STATIC UINT32           GBackendCount = 0;
STATIC CONST EcBackend *GActive       = NULLPTR;
STATIC SysDevice       *GEcSysDev     = NULLPTR;
STATIC BOOL             GInitialized  = FALSE;

/* ============================================================================
 * Registration
 * ============================================================================ */
INT EcRegisterBackend(CONST EcBackend *Backend) {
    if (!Backend || !Backend->Name) RETURN(INCORRECT_VALUE);
    if (!Backend->Read || !Backend->Write) RETURN(INCORRECT_VALUE);
    if (GBackendCount >= EC_MAX_BACKENDS) RETURN(NO_MEMORY);

    /* Duplicate check */
    for (UINT32 I = 0; I < GBackendCount; I++) {
        if (GBackends[I] == Backend) RETURN(ALREADY_EXISTS);
    }

    GBackends[GBackendCount++] = Backend;
    RETURN(SUCCESS);
}

/* ============================================================================
 * Init — probe all backends, activate the first match
 * ============================================================================ */
INT EcInit(VOID) {
    if (GInitialized) RETURN(ALREADY_EXISTS);

    StdOutPrintf("ec: probing %u backend(s)...\n", GBackendCount);

    for (UINT32 I = 0; I < GBackendCount; I++) {
        CONST EcBackend *B = GBackends[I];
        if (!B->Probe) continue;

        if (B->Probe()) {
            INT Rc = B->Init ? B->Init() : SUCCESS;
            if (Rc != SUCCESS) {
                StdWarnPrintf("ec: backend '%s' probe ok but init failed (%d)\n",
                              B->Name, Rc);
                continue;
            }
            GActive = B;
            StdOutPrintf("ec: active backend = '%s'\n", B->Name);
            break;
        }
    }

    if (!GActive) {
        StdOutPrintf("ec: no supported controller found\n");
    }

    GInitialized = TRUE;

    /* SysDevice */
    if (GActive) {
        SysDevice *Parent = SysDeviceFind("LPC");
        if (!Parent) Parent = SysDeviceFind("ACPI");
        if (!Parent) Parent = SysDeviceGetRoot();

        GEcSysDev = SysDeviceCreate(Parent, "EC",
                                    "Embedded Controller",
                                    SYSDEV_TYPE_POWER);
        if (GEcSysDev) {
            SysDeviceSetProp(GEcSysDev, "backend", GActive->Name);
            SysDeviceSetProp(GEcSysDev, "access_mode",
                GActive->AccessMode == EC_ACCESS_STANDARD    ? "standard" :
                GActive->AccessMode == EC_ACCESS_INDEX_DATA  ? "index-data" :
                GActive->AccessMode == EC_ACCESS_MAILBOX     ? "mailbox" : "?");
            SysDeviceSetState(GEcSysDev, SYSDEV_STATE_ENABLED);
        }
    }

    RETURN(GActive ? SUCCESS : NOT_FOUND);
}

/* ============================================================================
 * Queries
 * ============================================================================ */
BOOL EcIsPresent(VOID) {
    return GActive != NULLPTR;
}

CONST CHAR *EcGetBackendName(VOID) {
    return GActive ? GActive->Name : "none";
}

SysDevice *EcGetSysDevice(VOID) {
    return GEcSysDev;
}

/* ============================================================================
 * Unified API — all delegate to the active backend
 * ============================================================================ */
INT EcRead(UINT8 Address, UINT8 *OutValue) {
    if (!GActive || !GActive->Read) RETURN(NOT_READY);
    return GActive->Read(Address, OutValue);
}

INT EcWrite(UINT8 Address, UINT8 Value) {
    if (!GActive || !GActive->Write) RETURN(NOT_READY);
    return GActive->Write(Address, Value);
}

INT EcReadBlock(UINT8 Address, UINT8 *OutBuf, UINT32 Count) {
    if (!GActive) RETURN(NOT_READY);
    if (GActive->ReadBlock) {
        return GActive->ReadBlock(Address, OutBuf, Count);
    }
    /* Fallback: byte-by-byte */
    for (UINT32 I = 0; I < Count; I++) {
        INT Rc = GActive->Read((UINT8)(Address + I), &OutBuf[I]);
        if (Rc != SUCCESS) RETURN(Rc);
    }
    RETURN(SUCCESS);
}

INT EcQueryEvent(UINT8 *OutEventCode) {
    if (!GActive) RETURN(NOT_READY);
    if (!GActive->Query) RETURN(NOT_SUPPORTED);
    return GActive->Query(OutEventCode);
}

BOOL EcSciPending(VOID) {
    if (!GActive || !GActive->SciPending) return FALSE;
    return GActive->SciPending();
}

VOID EcDumpState(VOID) {
    if (!GActive) {
        StdOutPrintf("ec: no active backend\n");
        return;
    }
    StdOutPrintf("ec: backend = %s\n", GActive->Name);
    if (GActive->DumpState) GActive->DumpState();
}

VOID EcShutdown(VOID) {
    if (!GActive) {
        StdOutPrintf("ec: no active backend, skipping EC shutdown\n");
        return;
    }
    if (!GActive->Shutdown) {
        StdOutPrintf("ec: backend '%s' has no shutdown hook\n",
                     GActive->Name);
        return;
    }
    StdOutPrintf("ec: running '%s' shutdown hook...\n", GActive->Name);
    GActive->Shutdown();
}

/* Known quirks table */
STATIC CONST EcQuirk GQuirks[] = {
    {
        .Name       = "IRU EC10IS2",
        .Vendor     = "IRU",
        .Model      = "EC10IS2",
        .Flags      = EC_QUIRK_HAS_CPU_TEMP |
                      EC_QUIRK_HAS_FAN_DUTY |
                      EC_QUIRK_HAS_LID_STATE,
        .CpuTempReg     = 0x02,
        .GpuTempReg     = 0x03,
        .FanDutyReg     = 0x08,
        .BatteryCapReg  = 0x40,
        .LidStateReg    = 0x5C,
        .KbBacklightReg = 0x83,
        .TempOffset     = 0,
        .TempScale      = 1,
        .UserWritableAddrs = { 0x08, 0x83 },   /* fan duty, kb backlight */
        .UserWritableCount = 2,
    },
};

STATIC CONST UINT32 GQuirkCount = sizeof(GQuirks) / sizeof(GQuirks[0]);
STATIC CONST EcQuirk *GActiveQuirk = NULLPTR;

/*
 * Detect system vendor/model from DMI/SMBIOS
 */
STATIC VOID EcDetectSystem(CONST CHAR **OutVendor, CONST CHAR **OutModel) {
    if (!SmbiosIsAvailable()) {
        *OutVendor = NULLPTR;
        *OutModel  = NULLPTR;
        return;
    }
    *OutVendor = SmbiosGetSysVendor();
    *OutModel  = SmbiosGetProductName();
    if ((*OutVendor)[0] == '\0') *OutVendor = NULLPTR;
    if ((*OutModel)[0] == '\0')  *OutModel  = NULLPTR;
}

/*
 * Find matching quirk based on vendor/model
 */
STATIC CONST EcQuirk *EcFindQuirk(CONST CHAR *Vendor, CONST CHAR *Model) {
    if (!Vendor && !Model) {
        /* Return default (last entry) */
        return &GQuirks[GQuirkCount - 1];
    }
    
    for (UINT32 I = 0; I < GQuirkCount; I++) {
        CONST EcQuirk *Q = &GQuirks[I];
        
        /* Check vendor match */
        if (Vendor && Q->Vendor) {
            if (StrCaseCmp(Vendor, Q->Vendor) != 0) {
                continue;
            }
        }
        
        /* Check model match (substring) */
        if (Model && Q->Model) {
            if (StrStr(Model, Q->Model) == NULLPTR) {
                continue;
            }
        }
        
        /* Both match (or both are NULL for default) */
        if ((Vendor == NULLPTR || Q->Vendor != NULLPTR) &&
            (Model == NULLPTR || Q->Model != NULLPTR)) {
            return Q;
        }
    }
    
    /* Return default */
    return &GQuirks[GQuirkCount - 1];
}

VOID EcQuirksInit(VOID) {
    CONST CHAR *Vendor = NULLPTR;
    CONST CHAR *Model = NULLPTR;
    
    EcDetectSystem(&Vendor, &Model);
    GActiveQuirk = EcFindQuirk(Vendor, Model);
    
    if (GActiveQuirk) {
        StdOutPrintf("ec: using quirk '%s'\n", GActiveQuirk->Name);
    } else {
        StdErrPrintf("ec: no matching quirk found, using default\n");
        GActiveQuirk = &GQuirks[GQuirkCount - 1];
    }
}

CONST EcQuirk *EcGetQuirk(VOID) {
    if (!GActiveQuirk) {
        EcQuirksInit();
    }
    return GActiveQuirk;
}

INT EcSetQuirkByName(CONST CHAR *Name) {
    if (!Name) RETURN(INCORRECT_VALUE);
    
    for (UINT32 I = 0; I < GQuirkCount; I++) {
        if (StrCaseCmp(GQuirks[I].Name, Name) == 0) {
            GActiveQuirk = &GQuirks[I];
            StdOutPrintf("ec: quirk set to '%s'\n", Name);
            RETURN(SUCCESS);
        }
    }
    StdErrPrintf("ec: quirk '%s' not found\n", Name);
    RETURN(NOT_FOUND);
}

VOID EcListQuirks(VOID) {
    StdOutPrintf("Available EC quirks:\n");
    for (UINT32 I = 0; I < GQuirkCount; I++) {
        CONST EcQuirk *Q = &GQuirks[I];
        StdOutPrintf("  [%u] %s (vendor=%s, model=%s)\n",
                     I, Q->Name,
                     Q->Vendor ? Q->Vendor : "any",
                     Q->Model ? Q->Model : "any");
        StdOutPrintf("       flags=0x%X cpu=0x%02X gpu=0x%02X fan=0x%02X\n",
                     Q->Flags, Q->CpuTempReg, Q->GpuTempReg, Q->FanDutyReg);
    }
    StdOutPrintf("Active quirk: %s\n",
                 GActiveQuirk ? GActiveQuirk->Name : "none");
}
