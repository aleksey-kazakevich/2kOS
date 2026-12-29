#pragma once

#include <SysDevice.h>
#include <SpinLock.h>
#include <KDriver.h>
#include <Types.h>

/* ============================================================================
 * ITE IT8518E — Combined Super I/O + Embedded Controller
 *
 * The chip exposes two independent interfaces:
 *
 *   1. Super I/O configuration registers — accessed via an index/data port
 *      pair (default 0x2E/0x2F). Entry sequence is two writes of 0x87 to
 *      the index port; exit is a single write of 0xAA. Inside, Logical
 *      Devices (LDN) are selected by writing to register 0x07.
 *
 *   2. Embedded Controller — accessed via the standard ACPI EC I/O ports
 *      0x62 (data) and 0x66 (command/status). EC RAM is 256 bytes and
 *      holds fan curves, temperature readings, battery state, LED bits,
 *      and vendor-specific flags.
 *
 * IT8518E is usually the ACPI EC that the DSDT talks to via OpRegion
 * SpaceId=3 (EmbeddedControl). Once this driver is up, AML methods like
 * _TMP, _FAN, _BIF start working automatically through the existing
 * Aml.c SpaceId=3 path — we just need to implement EcRead/EcWrite.
 *
 * SAFETY NOTE: writing arbitrary EC RAM bytes on a real laptop can:
 *   - change fan curves (overheat risk)
 *   - disable battery charging
 *   - toggle power states
 * Therefore all EcWrite calls are gated behind a root-only check and
 * a "known-safe" address mask.
 * ============================================================================ */

/* ---- Super I/O index/data ports ---- */
#define IT8518_SIO_INDEX            0x2E
#define IT8518_SIO_DATA             0x2F
#define IT8518_SIO_INDEX_ALT        0x4E    /* some boards use this */
#define IT8518_SIO_DATA_ALT         0x4F

/* ---- Super I/O entry/exit magic ---- */
#define IT8518_SIO_ENTER_KEY        0x87
#define IT8518_SIO_EXIT_KEY         0xAA

/* ---- Super I/O configuration registers ---- */
#define IT8518_REG_CHIPID           0x20    /* high byte of chip ID */
#define IT8518_REG_CHIPID2          0x21    /* low byte of chip ID */
#define IT8518_REG_CHIPVER          0x22    /* device revision */
#define IT8518_REG_LDN              0x07    /* logical device select */
#define IT8518_REG_LDN_ACTIVATE     0x30    /* LDN activate (bit 0) */
#define IT8518_REG_LDN_IO_BASE_HI   0x60
#define IT8518_REG_LDN_IO_BASE_LO   0x61
#define IT8518_REG_LDN_IRQ          0x70
#define IT8518_REG_LDN_DMA          0x74
#define IT8518_REG_GLOBAL_CTRL      0x23
#define IT8518_REG_GLOBAL_RESET     0x02

/* ---- Expected chip ID for IT8518E ---- */
#define IT8518_CHIPID_HIGH          0x85    /* 0x8518 -> high byte 0x85 */
#define IT8518_CHIPID_LOW           0x18    /* 0x8518 -> low byte  0x18 */

/* ---- Logical Device Numbers (LDN) ---- */
#define IT8518_LDN_FLOPPY           0x00
#define IT8518_LDN_LPT              0x01
#define IT8518_LDN_COM1             0x02
#define IT8518_LDN_COM2             0x03
#define IT8518_LDN_SWUC             0x04    /* Smart Card / Wake-Up */
#define IT8518_LDN_KEYBOARD         0x05
#define IT8518_LDN_MOUSE            0x06
#define IT8518_LDN_GPIO             0x07
#define IT8518_LDN_GPIO2            0x08
#define IT8518_LDN_ACPI             0x0A
#define IT8518_LDN_HWM              0x0B    /* Hardware Monitor */
#define IT8518_LDN_EC_CHANNEL0      0x10    /* EC interface, channel 0 */
#define IT8518_LDN_EC_CHANNEL1      0x11    /* EC interface, channel 1 */
#define IT8518_LDN_MAILBOX          0x12
#define IT8518_LDN_RTC              0x14

/* ---- EC I/O ports (standard ACPI EC) ---- */
#define IT8518_EC_DATA_PORT         0x62
#define IT8518_EC_CMD_PORT          0x66

/* ---- EC status register bits (read from CMD port) ---- */
#define IT8518_EC_STS_OBF           (1 << 0)    /* Output Buffer Full */
#define IT8518_EC_STS_IBF           (1 << 1)    /* Input Buffer Full */
#define IT8518_EC_STS_CMD           (1 << 3)    /* last write was a command */
#define IT8518_EC_STS_BURST         (1 << 4)    /* burst mode active */
#define IT8518_EC_STS_SCI           (1 << 5)    /* SCI pending */
#define IT8518_EC_STS_SMI           (1 << 6)    /* SMI pending */

/* ---- EC commands ---- */
#define IT8518_EC_CMD_READ          0x80    /* read EC RAM byte */
#define IT8518_EC_CMD_WRITE         0x81    /* write EC RAM byte */
#define IT8518_EC_CMD_BURST_EN      0x82    /* enter burst mode */
#define IT8518_EC_CMD_BURST_DIS     0x83    /* exit burst mode */
#define IT8518_EC_CMD_QUERY         0x84    /* query pending EC event */
#define IT8518_EC_CMD_GET_EC_ID     0xD9    /* vendor: get EC firmware ID */

/* ---- EC RAM layout (typical for IT8518E; vendor-specific) ----
 *
 * These addresses are common across many OEM implementations but are
 * NOT guaranteed. Always cross-check with the laptop's DSDT — the
 * Field() declarations inside OpRegion(ECAM, SystemIO, ...) tell you
 * exactly which EC RAM byte corresponds to which function.
 */
#define IT8518_ECRAM_FAN_DUTY       0x47    /* fan duty cycle (0..100%) */
#define IT8518_ECRAM_CPU_TEMP       0x70    /* CPU temp, degrees C */
#define IT8518_ECRAM_GPU_TEMP       0x71    /* GPU temp, degrees C */
#define IT8518_ECRAM_BAT_CAPACITY   0x40    /* battery capacity % */
#define IT8518_ECRAM_BAT_VOLTAGE    0x42    /* battery voltage, 16-bit */
#define IT8518_ECRAM_BAT_CURRENT    0x44    /* battery current, 16-bit */
#define IT8518_ECRAM_KB_BACKLIGHT   0x83    /* keyboard backlight level */
#define IT8518_ECRAM_LID_STATE      0x5C    /* lid open/closed */
#define IT8518_ECRAM_FN_KEY_CODE    0x81    /* last Fn key scancode */

/* ---- EC RAM write whitelist (addresses user-space may modify) ----
 *
 * Anything not in this list is rejected by It8518EcWriteUser().
 * This is a safety net: even if a buggy user program tries to write
 * a fan curve or battery register, the driver refuses.
 */
#define IT8518_ECRAM_USER_WRITABLE_MASK  \
    ( (1ULL << IT8518_ECRAM_FAN_DUTY)       | \
      (1ULL << IT8518_ECRAM_KB_BACKLIGHT) )

/* ---- Timeouts ---- */
#define IT8518_EC_WAIT_TIMEOUT_US   10000   /* 10 ms per EC transaction */
#define IT8518_SIO_WAIT_TIMEOUT_US  1000    /* 1 ms for Super I/O */

/* ---- Public state ---- */
typedef struct {
    BOOL        Present;            /* chip detected */
    BOOL        EcReady;            /* EC interface responding */
    UINT16      ChipId;             /* 0x8518 for IT8518E */
    UINT8       ChipRevision;
    UINT16      SioIndexPort;       /* 0x2E or 0x4E */
    UINT16      SioDataPort;
    UINT8       EcId[8];            /* EC firmware ID string (if known) */
    UINT32      ReadCount;
    UINT32      WriteCount;
    UINT32      TimeoutCount;
    UINT32      SciEventCount;
    SysDevice  *SysDev;
    SysDevice  *EcSysDev;
    SysDevice  *SioSysDev;
    KDriver    *Driver;
    SpinLock    Lock;
} It8518StateStruct;

/* ============================================================================
 * Lifecycle
 * ============================================================================ */
INT  It8518Init(VOID);
BOOL It8518IsPresent(VOID);

/* ============================================================================
 * Super I/O configuration space
 * ============================================================================ */
VOID It8518SioEnter(VOID);
VOID It8518SioExit(VOID);
UINT8 It8518SioReadReg(UINT8 Reg);
VOID  It8518SioWriteReg(UINT8 Reg, UINT8 Value);
VOID  It8518SioSelectLdn(UINT8 Ldn);
UINT8 It8518SioReadLdnReg(UINT8 Ldn, UINT8 Reg);
VOID  It8518SioWriteLdnReg(UINT8 Ldn, UINT8 Reg, UINT8 Value);
BOOL  It8518SioActivateLdn(UINT8 Ldn);

VOID It8518Shutdown(VOID);

/* ============================================================================
 * Embedded Controller RAM access
 *
 * EcRead/EcWrite are the primitives. They wait for IBF to clear before
 * sending the command, then wait for OBF before reading the response.
 * All of this happens under the EC lock because the EC is a shared
 * resource (ACPI AML also talks to it via OpRegion SpaceId=3).
 * ============================================================================ */
INT  It8518EcRead(UINT8 Address, UINT8 *OutValue);
INT  It8518EcWrite(UINT8 Address, UINT8 Value);

/* User-space-safe write: rejects addresses not in the whitelist. */
INT  It8518EcWriteUser(UINT8 Address, UINT8 Value);

/* Bulk read: reads Count bytes starting at Address. */
INT  It8518EcReadBlock(UINT8 Address, UINT8 *OutBuf, UINT32 Count);

/* ============================================================================
 * EC events
 * ============================================================================ */
INT  It8518EcQueryEvent(UINT8 *OutEventCode);
BOOL It8518EcSciPending(VOID);

/* ============================================================================
 * Diagnostics
 * ============================================================================ */
VOID It8518DumpState(VOID);
VOID It8518DumpEcRam(UINT8 Start, UINT32 Count);