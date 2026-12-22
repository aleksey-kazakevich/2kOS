#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Scheduler.h>
#include <Fs/Pipe.h>
#include <Return.h>
#include <Errno.h>

/* ============================================================================
 * Lifecycle
 * ========================================================================== */
INT PipeCreate(Pipe **OutPipe) {
    if (!OutPipe) RETURN(INCORRECT_VALUE);
    Pipe *P = (Pipe *)MemoryAllocate(sizeof(Pipe));
    if (!P) RETURN(NO_MEMORY);
    MemSet(P, 0, sizeof(Pipe));
    P->Buffer = (UINT8 *)MemoryAllocate(PIPE_BUF_SIZE);
    if (!P->Buffer) {
        MemoryFree(P);
        RETURN(NO_MEMORY);
    }
    P->Capacity   = PIPE_BUF_SIZE;
    P->Head       = 0;
    P->Tail       = 0;
    P->Count      = 0;
    SpinLockInit(&P->Lock);
    P->ReadWaiters  = NULLPTR;
    P->WriteWaiters = NULLPTR;
    P->ReadOpen     = 0;
    P->WriteOpen    = 0;
    P->RefCount     = 1;
    *OutPipe = P;
    RETURN(SUCCESS);
}

VOID PipeRef(Pipe *P) {
    if (P) __sync_fetch_and_add(&P->RefCount, 1);
}

VOID PipeUnref(Pipe *P) {
    if (!P) return;
    UINT32 Old = __sync_fetch_and_sub(&P->RefCount, 1);
    if (Old != 1) return;
    if (P->Buffer) MemoryFree(P->Buffer);
    MemoryFree(P);
}

/* ============================================================================
 * Wait-queue helpers (called under P->Lock)
 * ========================================================================== */
STATIC VOID PipeWakeReaders(Pipe *P) {
    PipeWaitEntry *W = P->ReadWaiters;
    while (W) {
        if (W->Task) TaskWakeup(W->Task);
        W = W->Next;
    }
}

STATIC VOID PipeWakeWriters(Pipe *P) {
    PipeWaitEntry *W = P->WriteWaiters;
    while (W) {
        if (W->Task) TaskWakeup(W->Task);
        W = W->Next;
    }
}

STATIC VOID PipeAddReaderWaiter(Pipe *P, PipeWaitEntry *E) {
    E->Task = GetCurrentTask();
    E->Next = P->ReadWaiters;
    P->ReadWaiters = E;
}

STATIC VOID PipeRemoveReaderWaiter(Pipe *P, PipeWaitEntry *E) {
    PipeWaitEntry **PP = &P->ReadWaiters;
    while (*PP) {
        if (*PP == E) { *PP = E->Next; return; }
        PP = &(*PP)->Next;
    }
}

STATIC VOID PipeAddWriterWaiter(Pipe *P, PipeWaitEntry *E) {
    E->Task = GetCurrentTask();
    E->Next = P->WriteWaiters;
    P->WriteWaiters = E;
}

STATIC VOID PipeRemoveWriterWaiter(Pipe *P, PipeWaitEntry *E) {
    PipeWaitEntry **PP = &P->WriteWaiters;
    while (*PP) {
        if (*PP == E) { *PP = E->Next; return; }
        PP = &(*PP)->Next;
    }
}

/* ============================================================================
 * PipeEnd
 * ========================================================================== */
PipeEnd *PipeEndCreate(Pipe *P, BOOL IsReader) {
    if (!P) return NULLPTR;
    PipeEnd *E = (PipeEnd *)MemoryAllocate(sizeof(PipeEnd));
    if (!E) return NULLPTR;
    E->P = P;
    E->IsReader = IsReader;
    PipeRef(P);
    if (IsReader) {
        __sync_fetch_and_add(&P->ReadOpen, 1);
    } else {
        __sync_fetch_and_add(&P->WriteOpen, 1);
    }
    return E;
}

VOID PipeEndDestroy(PipeEnd *End) {
    if (!End) return;
    if (End->P) {
        PipeUnref(End->P);
    }
    MemoryFree(End);
}

/* ============================================================================
 * Read — FIX: правильный паттерн ожидания (как в Linux wait_event)
 * ========================================================================== */
INT PipeRead(PipeEnd *End, VOID *Buf, UINT32 Size,
             UINT32 *OutRead, UINT32 Flags) {
    if (!End || !End->P || !Buf || !OutRead) RETURN(INCORRECT_VALUE);
    *OutRead = 0;
    if (Size == 0) RETURN(SUCCESS);
    if (!End->IsReader) RETURN(-EBADF);

    Pipe *P = End->P;
    UINT8 *Out = (UINT8 *)Buf;
    UINT32 Total = 0;
    BOOL NonBlock = (Flags & 00004000) != 0;

    while (Total < Size) {
        UINTPTR F = SpinLockAcquireIrq(&P->Lock);

        while (P->Count == 0) {
            if (P->WriteOpen == 0) {
                SpinLockReleaseIrq(&P->Lock, F);
                *OutRead = Total;
                RETURN(SUCCESS);  /* EOF */
            }
            if (NonBlock) {
                SpinLockReleaseIrq(&P->Lock, F);
                if (Total > 0) { *OutRead = Total; RETURN(SUCCESS); }
                RETURN(-EAGAIN);
            }

            PipeWaitEntry Waiter;
            Waiter.Task = GetCurrentTask();
            Waiter.Next = NULLPTR;
            PipeAddReaderWaiter(P, &Waiter);
            
            Task *Cur = GetCurrentTask();
            Cur->State = TASK_BLOCKED;
            
            SpinLockReleaseIrq(&P->Lock, F);

            LocalInterruptsEnable();
            asm VOLATILE("sti; hlt; cli" ::: "memory");
            
            F = SpinLockAcquireIrq(&P->Lock);
            PipeRemoveReaderWaiter(P, &Waiter);
            Cur->State = TASK_RUNNING;
        }

        UINT32 ToCopy = Size - Total;
        if (ToCopy > P->Count) ToCopy = P->Count;

        UINT32 First = P->Capacity - P->Tail;
        if (First > ToCopy) First = ToCopy;

        MemCpy(Out + Total, P->Buffer + P->Tail, First);
        if (ToCopy > First) {
            MemCpy(Out + Total + First, P->Buffer, ToCopy - First);
        }

        P->Tail = (P->Tail + ToCopy) % P->Capacity;
        P->Count -= ToCopy;
        Total += ToCopy;

        PipeWakeWriters(P);

        SpinLockReleaseIrq(&P->Lock, F);

        break;
    }

    *OutRead = Total;
    RETURN(SUCCESS);
}

INT PipeWrite(PipeEnd *End, CONST VOID *Buf, UINT32 Size,
              UINT32 *OutWritten, UINT32 Flags) {
    if (!End || !End->P || !Buf || !OutWritten) RETURN(INCORRECT_VALUE);
    *OutWritten = 0;
    if (Size == 0) RETURN(SUCCESS);
    if (End->IsReader) RETURN(-EBADF);

    Pipe *P = End->P;
    CONST UINT8 *In = (CONST UINT8 *)Buf;
    UINT32 Total = 0;
    BOOL NonBlock = (Flags & 00004000) != 0;

    while (Total < Size) {
        UINTPTR F = SpinLockAcquireIrq(&P->Lock);

        /* Broken pipe check */
        if (P->ReadOpen == 0) {
            SpinLockReleaseIrq(&P->Lock, F);
            if (Total > 0) { *OutWritten = Total; RETURN(SUCCESS); }
            RETURN(-EPIPE);
        }

        while (P->Count == P->Capacity) {
            if (NonBlock) {
                SpinLockReleaseIrq(&P->Lock, F);
                if (Total > 0) { *OutWritten = Total; RETURN(SUCCESS); }
                RETURN(-EAGAIN);
            }

            PipeWaitEntry Waiter;
            Waiter.Task = GetCurrentTask();
            Waiter.Next = NULLPTR;
            PipeAddWriterWaiter(P, &Waiter);
            
            Task *Cur = GetCurrentTask();
            Cur->State = TASK_BLOCKED;
            
            SpinLockReleaseIrq(&P->Lock, F);

            LocalInterruptsEnable();
            asm VOLATILE("sti; hlt; cli" ::: "memory");
            
            F = SpinLockAcquireIrq(&P->Lock);
            PipeRemoveWriterWaiter(P, &Waiter);
            Cur->State = TASK_RUNNING;

            if (P->ReadOpen == 0) {
                SpinLockReleaseIrq(&P->Lock, F);
                if (Total > 0) { *OutWritten = Total; RETURN(SUCCESS); }
                RETURN(-EPIPE);
            }
        }

        UINT32 Space = P->Capacity - P->Count;
        UINT32 ToCopy = Size - Total;
        if (ToCopy > Space) ToCopy = Space;

        UINT32 First = P->Capacity - P->Head;
        if (First > ToCopy) First = ToCopy;

        MemCpy(P->Buffer + P->Head, In + Total, First);
        if (ToCopy > First) {
            MemCpy(P->Buffer, In + Total + First, ToCopy - First);
        }

        P->Head = (P->Head + ToCopy) % P->Capacity;
        P->Count += ToCopy;
        Total += ToCopy;

        PipeWakeReaders(P);

        SpinLockReleaseIrq(&P->Lock, F);
    }

    *OutWritten = Total;
    RETURN(SUCCESS);
}

VOID PipeCloseEnd(PipeEnd *End) {
    if (!End || !End->P) return;
    Pipe *P = End->P;

    UINTPTR F = SpinLockAcquireIrq(&P->Lock);

    BOOL WasLastReader = FALSE;
    BOOL WasLastWriter = FALSE;
    if (End->IsReader) {
        if (P->ReadOpen > 0) P->ReadOpen--;
        WasLastReader = (P->ReadOpen == 0);
    } else {
        if (P->WriteOpen > 0) P->WriteOpen--;
        WasLastWriter = (P->WriteOpen == 0);
    }

    MemoryFree(End);

    SpinLockReleaseIrq(&P->Lock, F);

    if (WasLastReader) {
        PipeWakeWriters(P);
    }
    if (WasLastWriter) {
        PipeWakeReaders(P);
    }

    PipeUnref(P);
}
