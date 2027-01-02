#include <KObj/InputBuffer.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <KObj/KObj.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Return.h>
#include <Signal.h>

STATIC InputBuffer GInputBuf;
STATIC KObj       *GInputKObj = NULLPTR;

INT InputBufferInit(VOID) {
    MemSet(&GInputBuf, 0, sizeof(GInputBuf));
    SpinLockInit(&GInputBuf.Lock);
    ListInit(&GInputBuf.Subscribers);
    GInputBuf.Head = 0;
    GInputBuf.Tail = 0;
    GInputBuf.Count = 0;
    GInputBuf.DroppedCount = 0;
    return SUCCESS;
}

/*
 * Push an event. Called from IRQ context (Ps2KeyboardHandleIRQ,
 * Ps2MouseHandleIRQ, UsbHidMouseProcessReport).
 *
 * Rules:
 *   - Must be fast (no MemoryAllocate, no TaskBlock)
 *   - If buffer full — drop oldest event (ring overwrite)
 *   - Notify subscribers AFTER releasing the lock
 */
BOOL InputBufferPush(CONST InputEvent *Ev) {
    if (!Ev) return FALSE;

    UINT32 Head = __atomic_load_n(&GInputBuf.Head, __ATOMIC_RELAXED);
    UINT32 Tail = __atomic_load_n(&GInputBuf.Tail, __ATOMIC_RELAXED);
    UINT32 NextHead = (Head + 1) & INPUT_BUFFER_MASK;

    if (NextHead == Tail) {
        /* Buffer full — overwrite oldest (advance Tail) */
        __atomic_store_n(&GInputBuf.Tail, (Tail + 1) & INPUT_BUFFER_MASK,
                         __ATOMIC_RELEASE);
        GInputBuf.DroppedCount++;
    }

    GInputBuf.Slots[Head] = *Ev;
    __atomic_store_n(&GInputBuf.Head, NextHead, __ATOMIC_RELEASE);
    __atomic_fetch_add(&GInputBuf.Count, 1, __ATOMIC_RELAXED);

    /* Notify subscribers — but we must NOT call TaskWakeup under
     * the buffer lock (TaskWakeup takes per-CPU runqueue lock,
     * which would create a lock-order inversion with IRQ handlers).
     *
     * Solution: snapshot the subscriber list under a short lock,
     * then notify outside. */
    Task *Wakeups[32];
    UINT32 WakeupCount = 0;

    UINTPTR F = SpinLockAcquireIrq(&GInputBuf.Lock);
    ListHead *Pos;
    ListForEach(Pos, &GInputBuf.Subscribers) {
        InputSubscriber *S = ListEntry(Pos, InputSubscriber, Node);
        if (!(S->DeviceMask & Ev->Device)) continue;
        if (S->Flags & INPUT_NOTIFY_WAKEUP) {
            if (WakeupCount < 32) {
                Wakeups[WakeupCount++] = S->Task;
            }
        }
        if (S->Flags & INPUT_NOTIFY_SIGNAL) {
            /* Signal delivery is safe from IRQ — it just sets a
             * pending bit in the task struct. */
            SignalSendToTask(S->Task, S->SignalNumber, 0, 0);
        }
    }
    SpinLockReleaseIrq(&GInputBuf.Lock, F);

    for (UINT32 I = 0; I < WakeupCount; I++) {
        TaskWakeup(Wakeups[I]);
    }

    return TRUE;
}

/*
 * KObj Read operation — user-space reads events.
 *
 * Semantics:
 *   - read(buf, sizeof(InputEvent)) returns ONE event
 *   - if buffer empty and O_NONBLOCK not set — block via TaskBlock()
 *   - if buffer empty and O_NONBLOCK set — return 0 bytes
 */
STATIC INT InputBufferReadOp(KObj *Obj, UINT64 Off, VOID *Buf,
                              UINT32 Size, UINT32 *Read) {
    (VOID)Obj; (VOID)Off;
    if (!Buf || !Read) return INCORRECT_VALUE;
    if (Size < sizeof(InputEvent)) {
        *Read = 0;
        return INCORRECT_VALUE;
    }

    Task *Cur = GetCurrentTask();

    for (;;) {
        UINT32 Head = __atomic_load_n(&GInputBuf.Head, __ATOMIC_ACQUIRE);
        UINT32 Tail = __atomic_load_n(&GInputBuf.Tail, __ATOMIC_RELAXED);

        if (Head != Tail) {
            /* Event available */
            MemCpy(Buf, &GInputBuf.Slots[Tail], sizeof(InputEvent));
            __atomic_store_n(&GInputBuf.Tail,
                             (Tail + 1) & INPUT_BUFFER_MASK,
                             __ATOMIC_RELEASE);
            __atomic_fetch_sub(&GInputBuf.Count, 1, __ATOMIC_RELAXED);
            *Read = sizeof(InputEvent);
            return SUCCESS;
        }

        /* Empty — check O_NONBLOCK via FdEntry flags */
        BOOL NonBlock = FALSE;
        if (Cur) {
            FdEntry *E = FdGet(&Cur->Fds, /* need fd number... */ 0);
            /* Simplified: for now always block. Real impl needs fd. */
            (VOID)E;
        }
        if (NonBlock) {
            *Read = 0;
            return SUCCESS;
        }

        /* Block until woken by InputBufferPush */
        TaskBlock();
    }
}

STATIC VOID InputBufferDestroyOp(KObj *Obj) {
    (VOID)Obj;
    GInputKObj = NULLPTR;
}

STATIC KObjOperations GInputBufferOps = {
    .Read    = InputBufferReadOp,
    .Write   = NULLPTR,   /* read-only */
    .Destroy = InputBufferDestroyOp,
};

VOID KObjInitInputBuffer(VOID) {
    if (GInputKObj) return;
    InputBufferInit();

    KObj *KernelDir = KObjFindByPath("\\Kernel");
    if (!KernelDir) {
        KernelDir = KObjCreate(KObjGetRoot(), "Kernel",
                               KOBJ_TYPE_DIRECTORY, NULLPTR, NULLPTR);
    }
    if (!KernelDir) return;

    GInputKObj = KObjCreate(KernelDir, "InputBuffer",
                            KOBJ_TYPE_BUFFER, &GInputBufferOps, NULLPTR);
    KObjUnref(KernelDir);

    if (GInputKObj) {
        GInputKObj->Access = KOBJ_ACCESS_READ;  /* read-only! */
        StdOutPrintf("kobj: \\Kernel\\InputBuffer registered (read-only)\n");
    }
}

KObj *KObjGetInputBuffer(VOID) {
    if (!GInputKObj) return NULLPTR;
    KObjRef(GInputKObj);
    return GInputKObj;
}

/*
 * Subscription syscall implementation.
 */
INT InputSubscribe(UINT32 DeviceMask, UINT32 Flags) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return NO_OBJECT;

    /* Security: only root or tasks with CAP_INPUT_MONITOR */
    if (Cur->Euid != 0) {
        /* TODO: check capability when we have them */
        return PERMISSION_DENIED;
    }

    if (DeviceMask == 0) return INCORRECT_VALUE;

    InputSubscriber *S = (InputSubscriber *)MemoryAllocate(sizeof(*S));
    if (!S) return NO_MEMORY;

    MemSet(S, 0, sizeof(*S));
    S->Task = Cur;
    S->DeviceMask = DeviceMask;
    S->Flags = Flags;
    S->SignalNumber = 29;  /* SIGIO */
    ListInit(&S->Node);

    UINTPTR F = SpinLockAcquireIrq(&GInputBuf.Lock);
    ListAddTail(&GInputBuf.Subscribers, &S->Node);
    SpinLockReleaseIrq(&GInputBuf.Lock, F);

    return SUCCESS;
}

VOID InputUnsubscribeAllForTask(Task *T) {
    if (!T) return;
    UINTPTR F = SpinLockAcquireIrq(&GInputBuf.Lock);
    ListHead *Pos, *Next;
    ListForEachSafe(Pos, Next, &GInputBuf.Subscribers) {
        InputSubscriber *S = ListEntry(Pos, InputSubscriber, Node);
        if (S->Task == T) {
            ListDel(Pos);
            MemoryFree(S);
        }
    }
    SpinLockReleaseIrq(&GInputBuf.Lock, F);
}