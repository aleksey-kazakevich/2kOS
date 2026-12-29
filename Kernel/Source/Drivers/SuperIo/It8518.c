#include <Drivers/SuperIo/It8518.h>
#include <Mem/Allocator.h>
#include <Drivers/Ec.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Time/Timer.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SpinLock.h>
#include <Asm/Cpu.h>
#include <Asm/Io.h>
#include <Return.h>

/* ============================================================================
 * Private state
 * ============================================================================ */
typedef struct {
    BOOL     Present;
    BOOL     EcReady;
    UINT16   ChipId;
    UINT8    ChipRevision;
    UINT16   SioIndexPort;
    UINT16   SioDataPort;
    UINT32   ReadCount;
    UINT32   WriteCount;
    UINT32   TimeoutCount;
    UINT32   SciEventCount;
    SpinLock Lock;
} It8518State;

STATIC It8518State GState = {0};

/* ============================================================================
 * Super I/O helpers
 * ============================================================================ */
STATIC VOID SioEnter(VOID) {
    Outb(GState.SioIndexPort, IT8518_SIO_ENTER_KEY);
    IoWait();
    Outb(GState.SioIndexPort, IT8518_SIO_ENTER_KEY);
    IoWait();
}

STATIC VOID SioExit(VOID) {
    Outb(GState.SioIndexPort, IT8518_SIO_EXIT_KEY);
    IoWait();
}

STATIC UINT8 SioReadReg(UINT8 Reg) {
    Outb(GState.SioIndexPort, Reg);
    return Inb(GState.SioDataPort);
}

/* ============================================================================
 * Whitelist check — now driven by the active quirk
 *
 * Returns TRUE if the given EC RAM address is safe for user-space writes.
 * The list of allowed addresses comes from EcQuirk.UserWritableAddrs[].
 * ============================================================================ */
STATIC INLINE BOOL It8518IsUserWritable(UINT8 Address) {
    CONST EcQuirk *Q = EcGetQuirk();
    if (!Q || Q->UserWritableCount == 0) return FALSE;

    for (UINT8 I = 0; I < Q->UserWritableCount; I++) {
        if (Q->UserWritableAddrs[I] == Address) return TRUE;
    }
    return FALSE;
}

/* ============================================================================
 * Probe / Init / EC RAM access — без изменений
 * ============================================================================ */
STATIC BOOL It8518ProbePort(UINT16 IndexPort, UINT16 DataPort) {
    Outb(IndexPort, IT8518_SIO_ENTER_KEY); IoWait();
    Outb(IndexPort, IT8518_SIO_ENTER_KEY); IoWait();

    Outb(IndexPort, IT8518_REG_CHIPID); IoWait();
    UINT8 High = Inb(DataPort); IoWait();
    Outb(IndexPort, IT8518_REG_CHIPID2); IoWait();
    UINT8 Low = Inb(DataPort); IoWait();

    Outb(IndexPort, IT8518_SIO_EXIT_KEY); IoWait();

    return (High == IT8518_CHIPID_HIGH && Low == IT8518_CHIPID_LOW);
}

STATIC BOOL It8518Probe(VOID) {
    if (It8518ProbePort(IT8518_SIO_INDEX, IT8518_SIO_DATA)) {
        GState.SioIndexPort = IT8518_SIO_INDEX;
        GState.SioDataPort  = IT8518_SIO_DATA;
        return TRUE;
    }
    if (It8518ProbePort(IT8518_SIO_INDEX_ALT, IT8518_SIO_DATA_ALT)) {
        GState.SioIndexPort = IT8518_SIO_INDEX_ALT;
        GState.SioDataPort  = IT8518_SIO_DATA_ALT;
        return TRUE;
    }
    return FALSE;
}

INT It8518Init(VOID) {
    SpinLockInit(&GState.Lock);

    SioEnter();
    GState.ChipId = ((UINT16)SioReadReg(IT8518_REG_CHIPID) << 8) |
                    SioReadReg(IT8518_REG_CHIPID2);
    GState.ChipRevision = SioReadReg(IT8518_REG_CHIPVER);
    SioExit();

    UINT8 Sts = Inb(IT8518_EC_CMD_PORT);
    if (Sts == 0xFF) {
        StdWarnPrintf("it8518: EC interface not responding (0xFF)\n");
        RETURN(DEVICE_ERROR);
    }

    {
        UINT8 Dummy = 0;
        UINT64 Timeout = TimerTicks() + TimerMsToTicks(10);
        while (TimerTicks() < Timeout) {
            if (!(Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_IBF)) break;
            CpuPause();
        }
        if (Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_IBF) {
            StdWarnPrintf("it8518: EC IBF stuck\n");
            RETURN(DEVICE_ERROR);
        }

        Outb(IT8518_EC_CMD_PORT, IT8518_EC_CMD_READ);

        Timeout = TimerTicks() + TimerMsToTicks(10);
        while (TimerTicks() < Timeout) {
            if (!(Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_IBF)) break;
            CpuPause();
        }
        Outb(IT8518_EC_DATA_PORT, 0x00);

        Timeout = TimerTicks() + TimerMsToTicks(10);
        while (TimerTicks() < Timeout) {
            if (Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_OBF) break;
            CpuPause();
        }
        if (!(Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_OBF)) {
            StdWarnPrintf("it8518: EC read test timed out\n");
            RETURN(DEVICE_ERROR);
        }
        Dummy = Inb(IT8518_EC_DATA_PORT);
        (VOID)Dummy;
    }

    GState.EcReady = TRUE;
    GState.Present = TRUE;

    StdOutPrintf("it8518: IT%04X rev %u at ports 0x%X/0x%X, EC ready\n",
                 GState.ChipId, GState.ChipRevision,
                 GState.SioIndexPort, GState.SioDataPort);
    RETURN(SUCCESS);
}

/* ============================================================================
 * EC RAM access
 * ============================================================================ */
STATIC INT EcWaitIbfClear(VOID) {
    UINT64 Timeout = TimerTicks() + TimerMsToTicks(10);
    while (TimerTicks() < Timeout) {
        if (!(Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_IBF)) return SUCCESS;
        CpuPause();
    }
    GState.TimeoutCount++;
    RETURN(TIMEOUT);
}

STATIC INT EcWaitObf(VOID) {
    UINT64 Timeout = TimerTicks() + TimerMsToTicks(10);
    while (TimerTicks() < Timeout) {
        if (Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_OBF) return SUCCESS;
        CpuPause();
    }
    GState.TimeoutCount++;
    RETURN(TIMEOUT);
}

STATIC INT It8518Read(UINT8 Address, UINT8 *OutValue) {
    if (!GState.EcReady || !OutValue) RETURN(INCORRECT_VALUE);

    UINTPTR F = SpinLockAcquireIrq(&GState.Lock);

    INT Rc = EcWaitIbfClear();
    if (Rc != SUCCESS) goto done;
    Outb(IT8518_EC_CMD_PORT, IT8518_EC_CMD_READ);

    Rc = EcWaitIbfClear();
    if (Rc != SUCCESS) goto done;
    Outb(IT8518_EC_DATA_PORT, Address);

    Rc = EcWaitObf();
    if (Rc != SUCCESS) goto done;
    *OutValue = Inb(IT8518_EC_DATA_PORT);
    GState.ReadCount++;

done:
    SpinLockReleaseIrq(&GState.Lock, F);
    RETURN(Rc);
}

STATIC INT It8518Write(UINT8 Address, UINT8 Value) {
    if (!GState.EcReady) RETURN(NOT_READY);

    if (!It8518IsUserWritable(Address)) RETURN(PERMISSION_DENIED);

    UINTPTR F = SpinLockAcquireIrq(&GState.Lock);

    INT Rc = EcWaitIbfClear();
    if (Rc != SUCCESS) goto done;
    Outb(IT8518_EC_CMD_PORT, IT8518_EC_CMD_WRITE);

    Rc = EcWaitIbfClear();
    if (Rc != SUCCESS) goto done;
    Outb(IT8518_EC_DATA_PORT, Address);

    Rc = EcWaitIbfClear();
    if (Rc != SUCCESS) goto done;
    Outb(IT8518_EC_DATA_PORT, Value);
    GState.WriteCount++;

done:
    SpinLockReleaseIrq(&GState.Lock, F);
    RETURN(Rc);
}

STATIC INT It8518ReadBlock(UINT8 Address, UINT8 *OutBuf, UINT32 Count) {
    if (!OutBuf || Count == 0) RETURN(INCORRECT_VALUE);
    if ((UINT32)Address + Count > 256) RETURN(INCORRECT_VALUE);

    for (UINT32 I = 0; I < Count; I++) {
        INT Rc = It8518Read((UINT8)(Address + I), &OutBuf[I]);
        if (Rc != SUCCESS) RETURN(Rc);
    }
    RETURN(SUCCESS);
}

STATIC INT It8518Query(UINT8 *OutEventCode) {
    if (!GState.EcReady || !OutEventCode) RETURN(INCORRECT_VALUE);

    UINTPTR F = SpinLockAcquireIrq(&GState.Lock);

    INT Rc = EcWaitIbfClear();
    if (Rc != SUCCESS) { SpinLockReleaseIrq(&GState.Lock, F); RETURN(Rc); }
    Outb(IT8518_EC_CMD_PORT, IT8518_EC_CMD_QUERY);

    Rc = EcWaitObf();
    if (Rc != SUCCESS) { SpinLockReleaseIrq(&GState.Lock, F); RETURN(Rc); }
    *OutEventCode = Inb(IT8518_EC_DATA_PORT);
    GState.SciEventCount++;

    SpinLockReleaseIrq(&GState.Lock, F);
    RETURN(SUCCESS);
}

STATIC BOOL It8518SciPending(VOID) {
    if (!GState.EcReady) return FALSE;
    return (Inb(IT8518_EC_CMD_PORT) & IT8518_EC_STS_SCI) != 0;
}

/* ============================================================================
 * Shutdown hook — теперь читает регистры через квирк
 *
 * Policy:
 *   1. Log final thermal/fan state (diagnostics only).
 *   2. Drain pending SCI events.
 *   3. Do NOT write to EC RAM — ACPI _PTS(5) handles power-off.
 * ============================================================================ */
VOID It8518Shutdown(VOID) {
    if (!GState.EcReady) {
        StdOutPrintf("it8518: EC not ready, shutdown hook skipped\n");
        return;
    }

    CONST EcQuirk *Q = EcGetQuirk();
    StdOutPrintf("it8518: preparing EC for shutdown (quirk: %s)...\n",
                 Q ? Q->Name : "none");

    /* 1. Snapshot final state — только те регистры, которые квирк
     *    помечает как доступные. */
    if (Q && (Q->Flags & EC_QUIRK_HAS_CPU_TEMP)) {
        UINT8 CpuTemp = 0;
        if (It8518Read(Q->CpuTempReg, &CpuTemp) == SUCCESS) {
            if (CpuTemp > 90) {
                StdWarnPrintf("it8518: WARNING CPU at %u°C before "
                              "shutdown — fan must not be disabled\n",
                              CpuTemp);
            }
            StdOutPrintf("it8518: CPU temp = %u°C\n", CpuTemp);
        }
    }

    if (Q && (Q->Flags & EC_QUIRK_HAS_FAN_DUTY)) {
        UINT8 FanDuty = 0;
        if (It8518Read(Q->FanDutyReg, &FanDuty) == SUCCESS) {
            StdOutPrintf("it8518: fan duty = %u%%\n", FanDuty);
        }
    }

    if (Q && (Q->Flags & EC_QUIRK_HAS_LID_STATE)) {
        UINT8 LidState = 0;
        if (It8518Read(Q->LidStateReg, &LidState) == SUCCESS) {
            StdOutPrintf("it8518: lid = %s\n",
                         (LidState & 0x01) ? "closed" : "open");
        }
    }

    /* 2. Drain pending SCI events. */
    UINT32 Drained = 0;
    while (It8518SciPending() && Drained < 16) {
        UINT8 EventCode = 0;
        if (It8518Query(&EventCode) == SUCCESS) {
            StdOutPrintf("it8518: drained pending SCI event 0x%02X\n",
                         EventCode);
            Drained++;
        } else {
            break;
        }
    }
    if (Drained == 16) {
        StdWarnPrintf("it8518: SCI event drain limit reached, "
                      "some events may be lost\n");
    }

    /* 3. NOTE: no EC RAM writes. ACPI _PTS(5) handles power-off. */
    StdOutPrintf("it8518: EC ready for ACPI shutdown\n");
}

STATIC VOID It8518Dump(VOID) {
    CONST EcQuirk *Q = EcGetQuirk();
    StdOutPrintf("  chip:       IT%04X rev %u\n",
                 GState.ChipId, GState.ChipRevision);
    StdOutPrintf("  sio ports:  0x%X / 0x%X\n",
                 GState.SioIndexPort, GState.SioDataPort);
    StdOutPrintf("  ec ready:   %s\n", GState.EcReady ? "yes" : "no");
    StdOutPrintf("  quirk:      %s\n", Q ? Q->Name : "none");
    StdOutPrintf("  reads:      %u\n", GState.ReadCount);
    StdOutPrintf("  writes:     %u\n", GState.WriteCount);
    StdOutPrintf("  timeouts:   %u\n", GState.TimeoutCount);
    StdOutPrintf("  sci events: %u\n", GState.SciEventCount);
}

/* ============================================================================
 * Backend vtable
 * ============================================================================ */
STATIC CONST EcBackend GIt8518Backend = {
    .Name        = "IT8518E",
    .VendorId    = 0,
    .DeviceId    = 0,
    .Probe       = It8518Probe,
    .Init        = It8518Init,
    .Read        = It8518Read,
    .Write       = It8518Write,
    .ReadBlock   = It8518ReadBlock,
    .Query       = It8518Query,
    .SciPending  = It8518SciPending,
    .DumpState   = It8518Dump,
    .Shutdown    = It8518Shutdown,
    .AccessMode  = EC_ACCESS_STANDARD,
};

INT It8518EcRegister(VOID) {
    return EcRegisterBackend(&GIt8518Backend);
}