#pragma once

#include <Scheduler.h>
#include <SpinLock.h>
#include <Types.h>

/*
 * Mutex — sleep-able mutual exclusion.
 *
 * Use this, not SpinLock, whenever the critical section can:
 *   - block (I/O, page fault, memory allocation that may sleep),
 *   - run for more than a few microseconds,
 *   - call into the VFS, GDL, network stack, or anything that
 *     itself may block.
 *
 * Rules:
 *   - NOT recursive. Locking the same mutex twice from one task
 *     is a bug and is detected (returns ALREADY_EXISTS on the
 *     second lock, or panics if MUTEX_DEBUG_RECURSIVE is set).
 *   - Must NOT be taken from IRQ context. The owner-tracking
 *     relies on GetCurrentTask(), which is meaningless in IRQ.
 *   - The same task that locked the mutex must unlock it. This
 *     is checked; unlocking from another task returns
 *     PERMISSION_DENIED and leaves the mutex untouched.
 *   - Uncontended lock/unlock is a single cmpxchg / store; no
 *     scheduler interaction, no interrupts disabled.
 *   - Contended lock blocks on a per-mutex wait queue. Wakeup
 *     happens on unlock; the woken task is the one that has
 *     been waiting the longest (FIFO).
 */

typedef struct Mutex {
    /*
     * 0 = unlocked, 1 = locked with no waiters, 2 = locked with
     * at least one waiter. The three-state encoding lets Unlock
     * decide whether to take the (slower) wakeup path without
     * touching the wait queue under the spinlock on the common
     * no-waiter case.
     */
    VOLATILE UINT32 State;

    /* Owner while locked. NULL when free. */
    Task *Owner;

    /* Recursion counter for debugging. Always 1 in correct code. */
    UINT32 Depth;

    /* Protects the wait queue and the slow-path state transition. */
    SpinLock Guard;

    /* FIFO wait queue. Tasks parked here have State == TASK_BLOCKED. */
    ListHead Waiters;

    /* Diagnostics. */
    CONST CHAR *Name;
} Mutex;

VOID MutexInit(Mutex *M, CONST CHAR *Name);
VOID MutexLock(Mutex *M);
BOOL MutexTryLock(Mutex *M);
VOID MutexUnlock(Mutex *M);

/* Register a mutex in the global held-list for MutexDumpHeld. */
VOID MutexRegister(Mutex *M);
VOID MutexUnregister(Mutex *M);