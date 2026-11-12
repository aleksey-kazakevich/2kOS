#pragma once

#include <Types.h>

/* Initialise power-management (sync/AP-stop readiness). Call once, after
 * PCacheInit() and before user-space starts. */
VOID PowerInit(VOID);

// Shutting down the system
VOID PowerShutdown(VOID);

// Rebooting the system
VOID PowerReboot(VOID);

// Check if the completion is in progress
BOOL PowerIsShuttingDown(VOID);

/* Halt the system without power-off or reboot. Never returns. */
VOID PowerHalt(VOID);

/* ============================================================================
 * Shutdown hooks
 *
 * A subsystem that owns data which must reach the disk before the machine
 * powers off (the desktop layout, the last file system changes, a journal)
 * registers a hook here. Hooks are called in reverse order of registration
 * (LIFO): the most recently initialised subsystem is the first to be torn
 * down. This is the same rule the kernel uses for C++ static destructors.
 *
 * Contract for a hook:
 *   - runs in task context, NOT in IRQ context;
 *   - interrupts are ENABLED, so the hook may sleep, take locks, and
 *     perform VFS / PCache I/O;
 *   - must not call PowerShutdown/PowerReboot/PowerHalt (obviously);
 *   - must not assume any other subsystem is still alive — by the time
 *     the hook is called, only the kernel core, VFS and PCache are
 *     guaranteed. Devices may already be stopped if they registered
 *     their own hook earlier.
 *
 * Return SUCCESS on success, or an error code. The return value is
 * logged, but a failure does NOT abort the shutdown — a broken hook
 * must never prevent the machine from going down.
 * ============================================================================ */

typedef INT (*PowerShutdownHook)(VOID);

INT PowerRegisterShutdownHook(PowerShutdownHook Hook);
INT PowerUnregisterShutdownHook(PowerShutdownHook Hook);
