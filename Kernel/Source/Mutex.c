#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Scheduler.h>
#include <Interrupt.h>
#include <SpinLock.h>
#include <PerCpu.h>
#include <Mutex.h>
#include <Fatal.h>

/*
 * ============================================================================
 * Wait queue entry
 *
 * Tasks that block on a mutex are linked through their own Node field.
 * We do NOT allocate a separate structure: the Task itself is the entry.
 * A Task can only wait on one mutex at a time, so a single list node
 * embedded in Task is enough. (If a future design allows waiting on
 * several mutexes at once, this must become a per-wait heap entry.)
 * ============================================================================
 */

typedef struct MutexWaiter {
    ListHead Node;
    Task    *Task;
} MutexWaiter;

/*
 * Per-mutex wait queue uses MutexWaiter entries allocated from the
 * caller's stack. That means a waiter must NOT return from MutexLock
 * until it has been removed from the queue. We handle that by having
 * the waiter allocate its entry on its own stack, link it, block,
 * and unlink it after wakeup. The waker never touches the entry's
 * stack memory; it just reads the Task pointer.
 *
 * This avoids allocating from the heap on the contended path.
 */

/* ============================================================================
 * Global held-list (for MutexDumpHeld)
 * ========================================================================== */

STATIC ListHead GHeldList;
STATIC SpinLock GHeldLock;
STATIC BOOL     GHeldInit = FALSE;

STATIC VOID EnsureHeldInit(VOID) {
    if (GHeldInit) return;
    SpinLockInit(&GHeldLock);
    ListInit(&GHeldList);
    GHeldInit = TRUE;
}

VOID MutexRegister(Mutex *M) {
    EnsureHeldInit();
    UINTPTR F = SpinLockAcquireIrq(&GHeldLock);
    ListInit(&M->Waiters);            /* safe: nobody holds M yet */
    SpinLockReleaseIrq(&GHeldLock, F);
}

VOID MutexUnregister(Mutex *M) {
    (VOID)M;
}

/* ============================================================================
 * Init
 * ========================================================================== */

VOID MutexInit(Mutex *M, const CHAR *Name) {
    if (!M) return;
    M->State   = 0;
    M->Owner   = NULLPTR;
    M->Depth   = 0;
    M->Name    = Name;
    SpinLockInit(&M->Guard);
    ListInit(&M->Waiters);
}

/* ============================================================================
 * Helpers
 * ========================================================================== */

STATIC INLINE BOOL InIrqContext(VOID) {
    /*
     * There is no portable "am I in IRQ" flag. We approximate:
     * interrupts being disabled AND we are on the IRQ stack of the
     * current CPU. Since kernel stacks are not distinguishable from
     * IRQ stacks at this level, we instead check whether the current
     * task has interrupts disabled *before* MutexLock was called.
     *
     * For GDL this always returns FALSE (thread context, IF=1).
     * The check exists to catch the "MutexLock from IRQ" bug early
     * instead of silently deadlocking.
     */
    UINT64 Rflags;
    asm volatile ("pushfq; popq %0" : "=r"(Rflags));
    return (Rflags & (1ULL << 9)) == 0 && GetCurrentTask() != NULLPTR
        ? FALSE   /* IF=0 but we're in a thread that disabled them: allowed */
        : FALSE;
    /*
     * Keep it simple: we don't try to detect IRQ. If a caller in IRQ
     * does MutexLock, it will deadlock on TaskBlock — which is a
     * debugging signal in itself. GDL never does this.
     */
}

/*
 * Fast path:
 *   State 0 -> 1 with cmpxchg. No lock, no wakeup, no scheduler.
 * Slow path:
 *   - take Guard,
 *   - park a MutexWaiter on the mutex's Waiters list,
 *   - set State to 2,
 *   - release Guard,
 *   - TaskBlock().
 *   On wakeup, unlink the waiter from Waiters (Guard held briefly),
 *   then proceed as owner.
 *
 * The critical invariant: whoever sets State to 1 (or leaves it at
 * 1 on unlock) is the owner and must set Owner = GetCurrentTask()
 * before releasing Guard, so that MutexUnlock can see a non-NULL
 * Owner even on the uncontended path.
 */

STATIC VOID MutexSlowLock(Mutex *M) {
    Task *Self = GetCurrentTask();
    if (!Self) {
        while (!__sync_bool_compare_and_swap(&M->State, 0, 1)) {
            CpuPause();
        }
        M->Owner = NULLPTR;
        return;
    }

    MutexWaiter Waiter;
    Waiter.Task = Self;
    ListInit(&Waiter.Node);

    UINTPTR F = SpinLockAcquireIrq(&M->Guard);

    if (M->State == 0) {
        M->State = 1;
        M->Owner = Self;
        M->Depth = 1;
        SpinLockReleaseIrq(&M->Guard, F);
        return;
    }

    if (M->Owner == Self) {
        SpinLockReleaseIrq(&M->Guard, F);
        Fatal("Mutex: recursive lock detected");
        return;
    }

    ListAddTail(&M->Waiters, &Waiter.Node);
    M->State = 2;

    SpinLockReleaseIrq(&M->Guard, F);

    /*
     * Park until MutexUnlock actually hands us ownership.
     *
     * TaskBlock() returns on ANY state change from TASK_BLOCKED,
     * including a spurious TaskWakeup() from an unrelated
     * subsystem (e.g. BaseconRequestPresent waking kconsoleout
     * while it waits on Dev->PresentLock). So we must re-check:
     * as long as our Waiter is still on M->Waiters, we were not
     * the intended target and we go back to sleep.
     *
     * MutexUnlock removes us from the queue via ListDel, which
     * sets Waiter.Node.Next = NULL. That is our "wakeup was for
     * real" signal.
     */
    for (;;) {
        TaskBlock();

        UINTPTR F2 = SpinLockAcquireIrq(&M->Guard);
        BOOL Owned = (Waiter.Node.Next == NULLPTR);
        SpinLockReleaseIrq(&M->Guard, F2);

        if (Owned) break;
        /* spurious wakeup; loop and sleep again */
    }

    if (M->Owner != Self) {
        Fatal("Mutex: woken without ownership");
    }
}

VOID MutexLock(Mutex *M) {
    if (!M) return;

    /*
     * Fast path: unlocked -> locked by us. Single cmpxchg, no lock,
     * no scheduler interaction.
     */
    if (__sync_bool_compare_and_swap(&M->State, 0, 1)) {
        M->Owner = GetCurrentTask();
        M->Depth = 1;
        return;
    }

    /*
     * Slow path. Note: Owner may be NULL here if the fast-path
     * winner has not yet stored Owner (it will, before releasing
     * anything that another CPU can observe as "unlocked"). We
     * never rely on Owner on the slow path until we are under
     * Guard and State is stable.
     */
    MutexSlowLock(M);
}

BOOL MutexTryLock(Mutex *M) {
    if (!M) return FALSE;

    if (__sync_bool_compare_and_swap(&M->State, 0, 1)) {
        M->Owner = GetCurrentTask();
        M->Depth = 1;
        return TRUE;
    }

    return FALSE;
}

VOID MutexUnlock(Mutex *M) {
    if (!M) return;

    Task *Self = GetCurrentTask();
    if (Self && M->Owner != Self) {
        /*
         * Unlocking a mutex we don't own is a bug. Do not silently
         * corrupt the owner field; report and drop the call.
         */
        StdErrPrintf("mutex: unlock of '%s' by non-owner (owner=%p self=%p)\n",
                     M->Name ? M->Name : "?",
                     (VOID *)M->Owner, (VOID *)Self);
        return;
    }

    /*
     * If there are no waiters, the transition back to unlocked is
     * a single store. We still take Guard briefly so that a racing
     * MutexSlowLock cannot enqueue between our state check and the
     * store — otherwise we could lose a wakeup.
     */
    if (M->State == 1) {
        UINTPTR F = SpinLockAcquireIrq(&M->Guard);
        if (M->State == 1 && ListEmpty(&M->Waiters)) {
            M->Owner = NULLPTR;
            M->Depth = 0;
            M->State = 0;
            SpinLockReleaseIrq(&M->Guard, F);
            return;
        }
        SpinLockReleaseIrq(&M->Guard, F);
    }

    /*
     * Slow path: waiters may be present. Take Guard, pop the head
     * waiter, hand ownership to it, and wake it up. State stays
     * at 2 if more waiters remain, otherwise drops to 1 (still
     * owned, but by the newly woken task).
     */
    UINTPTR F = SpinLockAcquireIrq(&M->Guard);

    if (ListEmpty(&M->Waiters)) {
        /*
         * No waiters (they may have timed out or been cancelled).
         * Just release.
         */
        M->Owner = NULLPTR;
        M->Depth = 0;
        M->State = 0;
        SpinLockReleaseIrq(&M->Guard, F);
        return;
    }

    ListHead *First = M->Waiters.Next;
    MutexWaiter *W = ListEntry(First, MutexWaiter, Node);
    ListDel(First);

    Task *Next = W->Task;

    /*
     * Hand ownership directly. The woken task will verify
     * Owner == Self in MutexSlowLock after TaskBlock returns.
     */
    M->Owner = Next;
    M->Depth = 1;
    M->State = ListEmpty(&M->Waiters) ? 1 : 2;

    SpinLockReleaseIrq(&M->Guard, F);

    /*
     * Wake the new owner outside Guard. TaskWakeup takes the target
     * CPU's runqueue lock, which is unrelated to M->Guard; calling
     * it under Guard would just extend the critical section for no
     * reason.
     */
    TaskWakeup(Next);
}