#include <Drivers/Acpi/Acpi.h>
#include <Drivers/Power.h>
#include <Mem/PageCache.h>
#include <Drivers/Ec.h>
#include <Time/Timer.h>
#include <Lib/String.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Asm/Cpu.h>
#include <Return.h>
#include <Smp.h>

/* ============================================================================
 * Configuration
 * ============================================================================ */

#define POWER_MAX_HOOKS 16

/* ============================================================================
 * State
 * ============================================================================ */

STATIC BOOL GShuttingDown = FALSE;
STATIC BOOL GPcacheReady  = FALSE;

STATIC PowerShutdownHook GHooks[POWER_MAX_HOOKS];
STATIC UINT32            GHookCount = 0;
STATIC SpinLock          GHookLock;

/* ============================================================================
 * Init
 * ============================================================================ */

VOID PowerInit(VOID) {
    SpinLockInit(&GHookLock);
    GHookCount = 0;
    MemSet(GHooks, 0, sizeof(GHooks));
    GPcacheReady = TRUE;
}

/* ============================================================================
 * Hook registry
 * ============================================================================ */

INT PowerRegisterShutdownHook(PowerShutdownHook Hook) {
    if (!Hook) RETURN(INCORRECT_VALUE);

    UINTPTR F = SpinLockAcquireIrq(&GHookLock);

    for (UINT32 I = 0; I < GHookCount; I++) {
        if (GHooks[I] == Hook) {
            SpinLockReleaseIrq(&GHookLock, F);
            RETURN(ALREADY_EXISTS);
        }
    }
    if (GHookCount >= POWER_MAX_HOOKS) {
        SpinLockReleaseIrq(&GHookLock, F);
        RETURN(NO_MEMORY);
    }

    GHooks[GHookCount++] = Hook;
    SpinLockReleaseIrq(&GHookLock, F);

    RETURN(SUCCESS);
}

INT PowerUnregisterShutdownHook(PowerShutdownHook Hook) {
    if (!Hook) RETURN(INCORRECT_VALUE);

    UINTPTR F = SpinLockAcquireIrq(&GHookLock);

    for (UINT32 I = 0; I < GHookCount; I++) {
        if (GHooks[I] == Hook) {
            for (UINT32 K = I; K + 1 < GHookCount; K++) {
                GHooks[K] = GHooks[K + 1];
            }
            GHooks[--GHookCount] = NULLPTR;
            SpinLockReleaseIrq(&GHookLock, F);
            RETURN(SUCCESS);
        }
    }

    SpinLockReleaseIrq(&GHookLock, F);
    RETURN(NOT_FOUND);
}

/* ============================================================================
 * Hook runner
 *
 * Runs in reverse order (LIFO) so that the most recently initialised
 * subsystem is the first to be torn down. Hooks are copied out of the
 * array under the lock, then invoked outside of it, so a hook may safely
 * unregister itself or another hook without deadlocking.
 * ============================================================================ */

STATIC VOID PowerRunHooks(VOID) {
    PowerShutdownHook Local[POWER_MAX_HOOKS];
    UINT32 Count;

    UINTPTR F = SpinLockAcquireIrq(&GHookLock);
    Count = GHookCount;
    for (UINT32 I = 0; I < Count; I++) {
        Local[I] = GHooks[I];
    }
    SpinLockReleaseIrq(&GHookLock, F);

    for (INT I = (INT)Count - 1; I >= 0; I--) {
        if (!Local[I]) continue;

        INT Rc = Local[I]();
        if (Rc != SUCCESS) {
            StdErrPrintf("power: shutdown hook %p failed (%d)\n",
                          (VOID *)(UINTPTR)Local[I], Rc);
            /* Never abort shutdown on a failed hook. */
        }
    }
}

/* ============================================================================
 * Sync + stop
 *
 * Order matters:
 *   1. Run hooks with interrupts ON. Hooks may do VFS I/O, which
 *      eventually blocks on disk IRQs — this must happen before
 *      LocalInterruptsDisable().
 *   2. Flush the page cache to disk. This may also block on IRQs.
 *   3. Only now disable local interrupts.
 *   4. Stop APs.
 *
 * Doing (1) or (2) after (3) deadlocks on the first PATA/SATA request.
 * ============================================================================ */

STATIC VOID PowerSyncAndStopOthers(VOID) {
    /* 1. Subsystem hooks (desktop layout, journals, …). */
    PowerRunHooks();

    /* 2. Push dirty pages to disk. */
    if (GPcacheReady) {
        PCacheFlushAll();
    }

    /* 3. No more I/O from us. */
    LocalInterruptsDisable();

    /* 4. APs enter an hlt loop after NMI. */
    StopOtherCpus();
}

/* ============================================================================
 * Halt loop
 * ============================================================================ */

STATIC VOID ATTRIBUTE(noreturn) PowerHaltLoop(VOID) {
    LocalInterruptsDisable();
    for (;;) Halt();
    __builtin_unreachable();
}

/* ============================================================================
 * Public entry points
 * ============================================================================ */

VOID PowerShutdown(VOID) {
    if (__sync_lock_test_and_set(&GShuttingDown, TRUE)) {
        PowerHaltLoop();
    }

    StdOutPrintf("\n");
    StdOutPrintf("power: shutting down...\n");

    /* 1. EC shutdown hook — runs BEFORE ACPI so the EC can prepare
     *    (drain SCI events, log thermal state, etc.). EC is the
     *    primary path; ACPI is the fallback. */
    EcShutdown();

    /* 2. Standard teardown: hooks, PCache flush, AP stop. */
    PowerSyncAndStopOthers();

    /* 3. ACPI S5. If it works, we never return. */
#ifdef CONFIG_ACPI
    AcpiShutdown();
#endif

    StdOutPrintf("power: ACPI shutdown failed, halting\n");
    PowerHaltLoop();
}

VOID PowerReboot(VOID) {
    if (__sync_lock_test_and_set(&GShuttingDown, TRUE)) {
        PowerHaltLoop();
    }

    StdOutPrintf("\n");
    StdOutPrintf("power: rebooting...\n");

    PowerSyncAndStopOthers();

    /* Try ACPI reset register / keyboard controller / CF9. */
#ifdef CONFIG_ACPI
    AcpiReboot();
#endif

    StdOutPrintf("power: ACPI reboot failed, halting\n");
    PowerHaltLoop();
}

VOID PowerHalt(VOID) {
    if (__sync_lock_test_and_set(&GShuttingDown, TRUE)) {
        PowerHaltLoop();
    }

    StdOutPrintf("\n");
    StdOutPrintf("power: halting...\n");

    PowerSyncAndStopOthers();

    /* No power-off, no reboot — just stop. */
    StdOutPrintf("power: system halted\n");
    PowerHaltLoop();
}

BOOL PowerIsShuttingDown(VOID) {
    return GShuttingDown;
}
