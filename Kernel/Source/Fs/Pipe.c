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
    P->ReadOpen     = 1;
    P->WriteOpen    = 1;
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
        /* Decrement the open count */
        Pipe *P = End->P;
        UINTPTR F = SpinLockAcquireIrq(&P->Lock);
        if (End->IsReader) {
            if (P->ReadOpen > 0) P->ReadOpen--;
        } else {
            if (P->WriteOpen > 0) P->WriteOpen--;
        }
        SpinLockReleaseIrq(&P->Lock, F);
        
        PipeUnref(End->P);
    }
    MemoryFree(End);
}

/* ============================================================================
 * Read
 *
 * Linux semantics:
 *   - Returns as soon as ANY data is available (partial read is normal)
 *   - Blocks if empty and writers exist
 *   - Returns 0 (EOF) if empty and no writers
 *   - Returns -EAGAIN if O_NONBLOCK and empty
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
    BOOL NonBlock = (Flags & 00004000) != 0;   /* O_NONBLOCK */

    while (Total < Size) {
        UINTPTR F = SpinLockAcquireIrq(&P->Lock);

        /* ---- Wait for data ---- */
        while (P->Count == 0) {
            if (P->WriteOpen == 0) {
                /* EOF — no writers left */
                SpinLockReleaseIrq(&P->Lock, F);
                *OutRead = Total;
                RETURN(SUCCESS);
            }
            if (NonBlock) {
                SpinLockReleaseIrq(&P->Lock, F);
                if (Total > 0) { *OutRead = Total; RETURN(SUCCESS); }
                RETURN(-EAGAIN);
            }

            /* Park ourselves until a writer wakes us */
            PipeWaitEntry Waiter;
            PipeAddReaderWaiter(P, &Waiter);
            SpinLockReleaseIrq(&P->Lock, F);

            TaskBlock();

            F = SpinLockAcquireIrq(&P->Lock);
            PipeRemoveReaderWaiter(P, &Waiter);
            /* loop re-checks P->Count */
        }

        /* ---- Copy data out of the ring ---- */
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

        /* Free space appeared — wake blocked writers */
        PipeWakeWriters(P);

        SpinLockReleaseIrq(&P->Lock, F);

        /*
         * Linux pipe read: return as soon as we have something.
         * Do NOT try to fill the user buffer in one syscall.
         */
        break;
    }

    *OutRead = Total;
    RETURN(SUCCESS);
}

/* ============================================================================
 * Write
 *
 * Linux semantics:
 *   - Blocks if full and readers exist
 *   - Returns -EPIPE if no readers (and no data written yet)
 *   - Returns -EAGAIN if O_NONBLOCK and full
 *   - Writes as much as fits; may be partial
 * ========================================================================== */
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

        /* ---- Wait for space ---- */
        while (P->Count == P->Capacity) {
            if (NonBlock) {
                SpinLockReleaseIrq(&P->Lock, F);
                if (Total > 0) { *OutWritten = Total; RETURN(SUCCESS); }
                RETURN(-EAGAIN);
            }

            PipeWaitEntry Waiter;
            PipeAddWriterWaiter(P, &Waiter);
            SpinLockReleaseIrq(&P->Lock, F);

            TaskBlock();

            F = SpinLockAcquireIrq(&P->Lock);
            PipeRemoveWriterWaiter(P, &Waiter);

            /* Re-check broken pipe after wakeup */
            if (P->ReadOpen == 0) {
                SpinLockReleaseIrq(&P->Lock, F);
                if (Total > 0) { *OutWritten = Total; RETURN(SUCCESS); }
                RETURN(-EPIPE);
            }
        }

        /* ---- Copy data into the ring ---- */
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

        /* Data appeared — wake blocked readers */
        PipeWakeReaders(P);

        SpinLockReleaseIrq(&P->Lock, F);
    }

    *OutWritten = Total;
    RETURN(SUCCESS);
}

/* ============================================================================
 * Close an end
 *
 * Decrements ReadOpen or WriteOpen. If the last end of one side is closed,
 * wakes all waiters on the other side so they can see EOF / EPIPE.
 * ========================================================================== */
VOID PipeCloseEnd(PipeEnd *End) {
    if (!End || !End->P) return;
    Pipe *P = End->P;
    
    UINTPTR F = SpinLockAcquireIrq(&P->Lock);
    BOOL WasLastReader = (End->IsReader && P->ReadOpen == 1);
    BOOL WasLastWriter = (!End->IsReader && P->WriteOpen == 1);
    SpinLockReleaseIrq(&P->Lock, F);
    
    /* Destroy the end (decrements counters) */
    PipeEndDestroy(End);
    
    /* Wake waiters if this was the last end of its type */
    if (WasLastReader) {
        PipeWakeWriters(P);  /* Writers see EPIPE */
    }
    if (WasLastWriter) {
        PipeWakeReaders(P);  /* Readers see EOF */
    }
}
