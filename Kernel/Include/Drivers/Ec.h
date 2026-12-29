#pragma once

#include <SysDevice.h>
#include <SpinLock.h>
#include <KDriver.h>
#include <Types.h>

/* ============================================================================
 * Embedded Controller — hardware abstraction layer
 *
 * EC controllers vary wildly across vendors (ITE, ENE, SMSC, Winbond,
 * Nuvoton, ...). Each vendor driver implements the EcBackend vtable and
 * registers itself via EcRegisterBackend(). The first backend that
 * successfully probes becomes the active one.
 *
 * All consumers — AML interpreter (OpRegion SpaceId=3), shell commands,
 * user-space via \Device\Ec — talk ONLY to this layer. They never know
 * which physical chip is underneath.
 *
 * Thread safety: the active backend pointer is set once during EcInit()
 * and never changes. Individual backend calls are responsible for their
 * own locking (most EC transactions need to serialize at the hardware
 * level anyway).
 * ============================================================================ */

/* EC access modes — some controllers expose RAM directly, others
 * require a command sequence (like IT8518E's 0x80/0x81 protocol). */
typedef enum {
    EC_ACCESS_STANDARD,     /* CMD_READ/CMD_WRITE via data+cmd ports */
    EC_ACCESS_INDEX_DATA,   /* index/data register pair */
    EC_ACCESS_MAILBOX,      /* mailbox-style (rare) */
} EcAccessMode;

/* ============================================================================
 * Backend vtable — every EC vendor driver implements this
 * ============================================================================ */
typedef struct EcBackend {
    CONST CHAR *Name;           /* "IT8518E", "ENE-KB9012", ... */
    UINT16      VendorId;       /* PCI VID if applicable, else 0 */
    UINT16      DeviceId;       /* PCI DID if applicable, else 0 */

    /* Probe: return TRUE if this backend owns the hardware.
     * Must NOT have side effects — just detect. */
    BOOL (*Probe)(VOID);

    /* Init: bring up the controller. Called once if Probe returned TRUE.
     * Returns SUCCESS or error code. */
    INT (*Init)(VOID);

    /* Read one byte from EC RAM at Address. */
    INT (*Read)(UINT8 Address, UINT8 *OutValue);

    /* Write one byte to EC RAM at Address.
     * Backends should enforce a safety whitelist internally. */
    INT (*Write)(UINT8 Address, UINT8 Value);

    /* Read Count bytes starting at Address into OutBuf.
     * Optional — if NULL, the abstraction falls back to N×Read. */
    INT (*ReadBlock)(UINT8 Address, UINT8 *OutBuf, UINT32 Count);

    /* Query the pending EC event code (for SCI dispatch).
     * Optional — if NULL, EcQuery returns NOT_SUPPORTED. */
    INT (*Query)(UINT8 *OutEventCode);

    /* Is an SCI event currently pending?
     * Optional — if NULL, EcSciPending returns FALSE. */
    BOOL (*SciPending)(VOID);

    VOID (*Shutdown)(VOID);

    /* Human-readable state dump (for `ec info`). */
    VOID (*DumpState)(VOID);

    /* Access mode hint — for diagnostics. */
    EcAccessMode AccessMode;
} EcBackend;

/* ============================================================================
 * Lifecycle
 * ============================================================================ */

/* Register a backend. Must be called before EcInit().
 * Multiple backends may be registered; EcInit() probes them in order
 * and activates the first one whose Probe() returns TRUE. */
INT  EcRegisterBackend(CONST EcBackend *Backend);

/* Probe all registered backends and activate the first match.
 * Call once, after all vendor drivers have registered. */
INT  EcInit(VOID);

/* Is any EC backend active? */
BOOL EcIsPresent(VOID);

/* Name of the active backend, or "none". */
CONST CHAR *EcGetBackendName(VOID);

/* ============================================================================
 * Unified API — consumers call these, never backend methods directly
 * ============================================================================ */
INT  EcRead(UINT8 Address, UINT8 *OutValue);
INT  EcWrite(UINT8 Address, UINT8 Value);
INT  EcReadBlock(UINT8 Address, UINT8 *OutBuf, UINT32 Count);
INT  EcQueryEvent(UINT8 *OutEventCode);
BOOL EcSciPending(VOID);
VOID EcDumpState(VOID);
VOID EcShutdown(VOID);

/* ============================================================================
 * SysDevice integration
 * ============================================================================ */
SysDevice *EcGetSysDevice(VOID);

/* ============================================================================
 * Backend registration helpers (called from vendor drivers)
 * ============================================================================ */

/* IT8518E / IT8xxx family */
INT  It8518EcRegister(VOID);

/* Add more here as you write them:
 * INT  EneEcRegister(VOID);
 * INT  SmscEcRegister(VOID);
 * INT  NuvotonEcRegister(VOID);
 */

/* Quirk flags - indicates which registers are valid */
#define EC_QUIRK_HAS_CPU_TEMP      (1 << 0)
#define EC_QUIRK_HAS_GPU_TEMP      (1 << 1)
#define EC_QUIRK_HAS_FAN_DUTY      (1 << 2)
#define EC_QUIRK_HAS_BATTERY       (1 << 3)
#define EC_QUIRK_HAS_LID_STATE     (1 << 4)
#define EC_QUIRK_HAS_KB_BACKLIGHT  (1 << 5)

/* EC Quirk structure */
typedef struct {
    CONST CHAR *Name;
    CONST CHAR *Vendor;
    CONST CHAR *Model;
    UINT32 Flags;
    UINT8 CpuTempReg;
    UINT8 GpuTempReg;
    UINT8 FanDutyReg;
    UINT8 BatteryCapReg;
    UINT8 LidStateReg;
    UINT8 KbBacklightReg;
    UINT8 TempOffset;
    UINT8 TempScale;
    UINT8 UserWritableAddrs[8];
    UINT8 UserWritableCount;
} EcQuirk;

/* Get the active quirk for the current system */
CONST EcQuirk *EcGetQuirk(VOID);

/* Initialize quirks system - call after DMI/SMBIOS is available */
VOID EcQuirksInit(VOID);

/* Override quirk by name (for debugging/testing) */
INT EcSetQuirkByName(CONST CHAR *Name);

/* List all available quirks */
VOID EcListQuirks(VOID);