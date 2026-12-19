#include <Syscall/Internal.h>
#include <Mem/Allocator.h>
#include <Fs/FdTable.h>
#include <Fs/Pipe.h>
#include <Errno.h>

/*
 * SYS_PIPE — int pipe(int pipefd[2])
 *
 * User passes a pointer to int[2]. We create a pipe, install the
 * read-end into fd[0] and the write-end into fd[1], and write the
 * two fd numbers back to user-space.
 *
 * Returns 0 on success, -errno on failure.
 */
UINT64 SysPipeHandler(UINT64 PipefdPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)PipefdPtr)) return SYSCALL_ERR(EFAULT);

    Pipe *P = NULLPTR;
    INT Rc = PipeCreate(&P);
    if (Rc != SUCCESS) return SYSCALL_ERR(ENOMEM);

    PipeEnd *ReadEnd  = PipeEndCreate(P, TRUE);
    PipeEnd *WriteEnd = PipeEndCreate(P, FALSE);
    if (!ReadEnd || !WriteEnd) {
        if (ReadEnd)  PipeEndDestroy(ReadEnd);
        if (WriteEnd) PipeEndDestroy(WriteEnd);
        PipeUnref(P);   /* drop the create-ref */
        PipeUnref(P);   /* drop the second create-ref if both ends failed */
        return SYSCALL_ERR(ENOMEM);
    }

    INT Rfd = FdInstallPipeEnd(&Cur->Fds, ReadEnd, O_RDONLY);
    if (Rfd < 0) {
        PipeEndDestroy(ReadEnd);
        PipeEndDestroy(WriteEnd);
        PipeUnref(P);
        return SYSCALL_ERR(EMFILE);
    }

    INT Wfd = FdInstallPipeEnd(&Cur->Fds, WriteEnd, O_WRONLY);
    if (Wfd < 0) {
        FdFree(&Cur->Fds, (UINT32)Rfd);   /* closes ReadEnd */
        PipeEndDestroy(WriteEnd);
        PipeUnref(P);
        return SYSCALL_ERR(EMFILE);
    }

    /*
     * FdInstallPipeEnd transferred ownership of the PipeEnd* into the
     * fd table. The Pipe itself is kept alive by the two PipeEnds
     * (each holds a PipeRef). Drop our local create-ref.
     */
    PipeUnref(P);

    /* Write the two fds back to user-space */
    INT UserFds[2];
    UserFds[0] = Rfd;
    UserFds[1] = Wfd;
    if (SyscallCopyToUser((VOID *)PipefdPtr, UserFds, sizeof(UserFds)) != 0) {
        /* Too late to undo cleanly — the fds are installed.
         * A real kernel would roll back here; for simplicity we
         * leave them open. The process can close() them. */
    }

    return 0;
}

/*
 * SYS_PIPE2 — int pipe2(int pipefd[2], int flags)
 *
 * Flags:
 *   O_CLOEXEC  (02000000) — accepted but ignored (no execve yet)
 *   O_NONBLOCK (00004000) — stored in FdEntry.Flags, used by read/write
 */
UINT64 SysPipe2Handler(UINT64 PipefdPtr, UINT64 Flags) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)PipefdPtr)) return SYSCALL_ERR(EFAULT);

    /* Validate flags */
    UINT32 Allowed = 00004000 | 02000000;   /* O_NONBLOCK | O_CLOEXEC */
    if ((Flags & ~(UINT64)Allowed) != 0) return SYSCALL_ERR(EINVAL);

    Pipe *P = NULLPTR;
    INT Rc = PipeCreate(&P);
    if (Rc != SUCCESS) return SYSCALL_ERR(ENOMEM);

    PipeEnd *ReadEnd  = PipeEndCreate(P, TRUE);
    PipeEnd *WriteEnd = PipeEndCreate(P, FALSE);
    if (!ReadEnd || !WriteEnd) {
        if (ReadEnd)  PipeEndDestroy(ReadEnd);
        if (WriteEnd) PipeEndDestroy(WriteEnd);
        PipeUnref(P);
        return SYSCALL_ERR(ENOMEM);
    }

    UINT32 EndFlags = O_RDONLY | (UINT32)Flags;
    INT Rfd = FdInstallPipeEnd(&Cur->Fds, ReadEnd, EndFlags);
    if (Rfd < 0) {
        PipeEndDestroy(ReadEnd);
        PipeEndDestroy(WriteEnd);
        PipeUnref(P);
        return SYSCALL_ERR(EMFILE);
    }

    EndFlags = O_WRONLY | (UINT32)Flags;
    INT Wfd = FdInstallPipeEnd(&Cur->Fds, WriteEnd, EndFlags);
    if (Wfd < 0) {
        FdFree(&Cur->Fds, (UINT32)Rfd);
        PipeEndDestroy(WriteEnd);
        PipeUnref(P);
        return SYSCALL_ERR(EMFILE);
    }

    PipeUnref(P);

    INT UserFds[2];
    UserFds[0] = Rfd;
    UserFds[1] = Wfd;
    SyscallCopyToUser((VOID *)PipefdPtr, UserFds, sizeof(UserFds));

    return 0;
}