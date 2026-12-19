#pragma once

#include <Scheduler.h>
#include <SpinLock.h>
#include <Types.h>

/*
 * Pipe — unidirectional byte stream between two processes.
 *
 * Linux-compatible semantics:
 *   - 64 KB ring buffer (Linux default for new pipes)
 *   - read() blocks when empty (unless O_NONBLOCK → EAGAIN)
 *   - write() blocks when full  (unless O_NONBLOCK → EAGAIN)
 *   - read() returns 0 (EOF) when all write-ends are closed
 *   - write() returns -EPIPE when all read-ends are closed
 *   - partial reads: returns as soon as any data is available
 *     (Linux behaviour, unlike files which fill the buffer)
 *
 * Reference counting:
 *   - Pipe lives while RefCount > 0 (each open end holds a ref)
 *   - ReadOpen/WriteOpen track how many readers/writers exist
 *   - Closing the last writer → readers see EOF
 *   - Closing the last reader  → writers see EPIPE
 */

#define PIPE_BUF_SIZE     65536   /* Linux default capacity */
#define PIPE_BUF_ATOMIC   4096    /* Linux: writes ≤ this are atomic */

typedef struct PipeWaitEntry {
    struct Task          *Task;
    struct PipeWaitEntry *Next;
} PipeWaitEntry;

typedef struct Pipe {
    UINT8   *Buffer;
    UINT32   Capacity;
    UINT32   Head;           /* next write position */
    UINT32   Tail;           /* next read position  */
    UINT32   Count;          /* bytes currently buffered */

    SpinLock Lock;

    PipeWaitEntry *ReadWaiters;   /* blocked readers */
    PipeWaitEntry *WriteWaiters;  /* blocked writers */

    VOLATILE UINT32 ReadOpen;     /* number of open read-ends */
    VOLATILE UINT32 WriteOpen;    /* number of open write-ends */
    VOLATILE UINT32 RefCount;     /* structural refcount */
} Pipe;

/*
 * One end of a pipe. Stored inside FdEntry when Kind == FD_KIND_PIPE.
 */
typedef struct PipeEnd {
    Pipe *P;
    BOOL  IsReader;   /* TRUE = read end, FALSE = write end */
} PipeEnd;

/* ---- Lifecycle ---- */
INT       PipeCreate(Pipe **OutPipe);
VOID      PipeRef(Pipe *P);
VOID      PipeUnref(Pipe *P);

/* ---- End management ---- */
PipeEnd  *PipeEndCreate(Pipe *P, BOOL IsReader);
VOID      PipeEndDestroy(PipeEnd *End);

/* ---- I/O ---- */
INT       PipeRead(PipeEnd *End, VOID *Buf, UINT32 Size,
                   UINT32 *OutRead, UINT32 Flags);
INT       PipeWrite(PipeEnd *End, CONST VOID *Buf, UINT32 Size,
                    UINT32 *OutWritten, UINT32 Flags);

/* ---- Close an end (decrements ReadOpen/WriteOpen, wakes waiters) ---- */
VOID      PipeCloseEnd(PipeEnd *End);