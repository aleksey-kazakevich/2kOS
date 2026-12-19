#include <Syscall/Internal.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Fs/FdTable.h>
#include <Fs/Pipe.h>
#include <Return.h>

/* ============================================================================
 * read / write / open / close / lseek / stat / getdents64
 * ========================================================================== */

UINT64 SysWriteHandler(UINT64 Fd, UINT64 BufPtr, UINT64 Count) {
    if (Count == 0) return 0;
    if (Count > 65536) Count = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if ((UINT64)BufPtr + Count < (UINT64)BufPtr) return SYSCALL_ERR(EFAULT);
    if ((UINT64)BufPtr + Count > 0x00007FFFFFFFFFFFULL) return SYSCALL_ERR(EFAULT);

    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);

    UINT32 Access = E->Flags & O_ACCMODE;
    if (Access != O_WRONLY && Access != O_RDWR) return SYSCALL_ERR(EBADF);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Count);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    if (SyscallCopyFromUser(KernelBuf, (CONST VOID *)BufPtr, Count) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }

    UINT32 Written = 0;
    INT Rc;

    if (E->Kind == FD_KIND_VFS) {
        if (E->Flags & O_APPEND) {
            VfsSeek(E->File, 0, SEEK_END);
        }
        Rc = VfsWrite(E->File, KernelBuf, (UINT32)Count, &Written);
        if (Rc == SUCCESS) E->Offset = E->File->FPos;
    } else if (E->Kind == FD_KIND_KOBJ) {
        if (!E->Obj->Ops || !E->Obj->Ops->Write) {
            MemoryFree(KernelBuf);
            return SYSCALL_ERR(EINVAL);
        }
        Rc = E->Obj->Ops->Write(E->Obj, 0, KernelBuf, (UINT32)Count, &Written);
    } else if (E->Kind == FD_KIND_PIPE) {
        if (!E->PipeEnd || E->PipeEnd->IsReader) {
            MemoryFree(KernelBuf);
            return SYSCALL_ERR(EBADF);
        }
        UINT32 Written = 0;
        Rc = PipeWrite(E->PipeEnd, KernelBuf, (UINT32)Count, &Written, E->Flags);
        MemoryFree(KernelBuf);
        if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
        return (UINT64)Written;
    } else {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EBADF);
    }

    MemoryFree(KernelBuf);
    if (Rc != SUCCESS) return SYSCALL_ERR(EIO);
    return (UINT64)Written;
}

UINT64 SysReadHandler(UINT64 Fd, UINT64 BufPtr, UINT64 Count) {
    if (Count == 0) return 0;
    if (Count > 65536) Count = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if ((UINT64)BufPtr + Count < (UINT64)BufPtr) return SYSCALL_ERR(EFAULT);
    if ((UINT64)BufPtr + Count > 0x00007FFFFFFFFFFFULL) return SYSCALL_ERR(EFAULT);

    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);
    UINT32 Access = E->Flags & O_ACCMODE;
    if (Access != O_RDONLY && Access != O_RDWR) return SYSCALL_ERR(EBADF);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Count);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    UINT32 Got = 0;
    INT Rc;

    if (E->Kind == FD_KIND_VFS) {
        Rc = VfsRead(E->File, KernelBuf, (UINT32)Count, &Got);
        if (Rc == SUCCESS) E->Offset = E->File->FPos;
    } else if (E->Kind == FD_KIND_KOBJ) {
        if (!E->Obj->Ops || !E->Obj->Ops->Read) {
            MemoryFree(KernelBuf);
            return SYSCALL_ERR(EINVAL);
        }
        Rc = E->Obj->Ops->Read(E->Obj, 0, KernelBuf, (UINT32)Count, &Got);
    } else if (E->Kind == FD_KIND_PIPE) {
        if (!E->PipeEnd || !E->PipeEnd->IsReader) {
            MemoryFree(KernelBuf);
            return SYSCALL_ERR(EBADF);
        }
        UINT32 Got = 0;
        Rc = PipeRead(E->PipeEnd, KernelBuf, (UINT32)Count, &Got, E->Flags);
        if (Rc < 0) {
            MemoryFree(KernelBuf);
            return SYSCALL_ERR((UINT64)(-Rc));
        }
        if (Got > 0 && SyscallCopyToUser((VOID *)BufPtr, KernelBuf, Got) != 0) {
            MemoryFree(KernelBuf);
            return SYSCALL_ERR(EFAULT);
        }
        MemoryFree(KernelBuf);
        return (UINT64)Got;     /* 0 = EOF */
    } else {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EBADF);
    }

    if (Rc != SUCCESS) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EIO);
    }

    if (Got > 0 && SyscallCopyToUser((VOID *)BufPtr, KernelBuf, Got) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }

    MemoryFree(KernelBuf);
    return (UINT64)Got;
}

UINT64 SysOpenAtHandler(UINT64 DirFd, UINT64 PathPtr,
                        UINT64 Flags, UINT64 Mode) {
    (VOID)Mode;

    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(ESRCH);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *BaseDir;
    if ((INT)DirFd == AT_FDCWD) {
        BaseDir = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
        if (!BaseDir) return SYSCALL_ERR(ENOENT);
        VfsInodeRef(BaseDir);
    } else {
        FdEntry *DirE = FdGet(&Cur->Fds, (UINT32)DirFd);
        if (!DirE || DirE->Kind != FD_KIND_VFS) return SYSCALL_ERR(EBADF);
        if (DirE->File->FInode->IMode != FT_DIR) return SYSCALL_ERR(ENOTDIR);
        BaseDir = DirE->File->FInode;
        VfsInodeRef(BaseDir);
    }

    UINT32 VfsFlags = 0;
    Rc = LinuxToVfsOpenFlags((UINT32)Flags, &VfsFlags);
    if (Rc != 0) {
        VfsInodeUnref(BaseDir);
        return SYSCALL_ERR(EINVAL);
    }

    VfsFile *File = NULLPTR;
    Rc = VfsOpen(BaseDir, Path, VfsFlags, &File);
    VfsInodeUnref(BaseDir);

    if (Rc != SUCCESS) {
        switch (Rc) {
        case NOT_FOUND:         return SYSCALL_ERR(ENOENT);
        case NO_MEMORY:         return SYSCALL_ERR(ENOMEM);
        case ALREADY_EXISTS:    return SYSCALL_ERR(EEXIST);
        case PERMISSION_DENIED: return SYSCALL_ERR(EACCES);
        case NOT_SUPPORTED:     return SYSCALL_ERR(ENOSYS);
        default:                return SYSCALL_ERR(EIO);
        }
    }

    if ((Flags & O_DIRECTORY) && File->FInode->IMode != FT_DIR) {
        VfsClose(File);
        return SYSCALL_ERR(ENOTDIR);
    }

    INT Fd = FdInstallVfs(&Cur->Fds, File, (UINT32)Flags);
    if (Fd < 0) {
        VfsClose(File);
        return SYSCALL_ERR(EMFILE);
    }
    return (UINT64)Fd;
}

UINT64 SysOpenHandler(UINT64 PathPtr, UINT64 Flags, UINT64 Mode) {
    return SysOpenAtHandler((UINT64)(INT64)AT_FDCWD, PathPtr, Flags, Mode);
}

UINT64 SysCloseHandler(UINT64 Fd) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    if (Fd >= FD_MAX) return SYSCALL_ERR(EBADF);
    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);

    FdFree(&Cur->Fds, (UINT32)Fd);
    return 0;
}

UINT64 SysLseekHandler(UINT64 Fd, UINT64 Offset, UINT64 Whence) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);
    if (E->Kind != FD_KIND_VFS) return SYSCALL_ERR(ESPIPE);

    INT Rc = VfsSeek(E->File, Offset, (INT)Whence);
    if (Rc != SUCCESS) return SYSCALL_ERR(EINVAL);

    E->Offset = E->File->FPos;
    return E->Offset;
}

UINT64 SysFstatHandler(UINT64 Fd, UINT64 StatBufPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    if (!IsUserPointer((VOID *)StatBufPtr)) return SYSCALL_ERR(EFAULT);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);
    if (E->Kind != FD_KIND_VFS) return SYSCALL_ERR(EINVAL);

    VfsStats St;
    INT Rc = VfsStat(E->File->FInode, &St);
    if (Rc != SUCCESS) return SYSCALL_ERR(EIO);

    LinuxStat64 LSt;
    VfsStatToLinux(&St, &LSt);

    if (SyscallCopyToUser((VOID *)StatBufPtr, &LSt, sizeof(LSt)) != 0)
        return SYSCALL_ERR(EFAULT);
    return 0;
}

UINT64 SysNewFstatAtHandler(UINT64 DirFd, UINT64 PathPtr,
                            UINT64 StatBufPtr, UINT64 Flags) {
    (VOID)Flags;
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(ESRCH);
    if (!IsUserPointer((VOID *)StatBufPtr)) return SYSCALL_ERR(EFAULT);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *BaseDir = NULLPTR;
    if ((INT)DirFd == AT_FDCWD) {
        BaseDir = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
        if (!BaseDir) return SYSCALL_ERR(ENOENT);
        VfsInodeRef(BaseDir);
    } else {
        FdEntry *DirE = FdGet(&Cur->Fds, (UINT32)DirFd);
        if (!DirE || DirE->Kind != FD_KIND_VFS) return SYSCALL_ERR(EBADF);
        BaseDir = DirE->File->FInode;
        VfsInodeRef(BaseDir);
    }

    VfsInode *Inode = NULLPTR;
    Rc = VfsWalk(BaseDir, Path, &Inode);
    VfsInodeUnref(BaseDir);
    if (Rc != SUCCESS) return SYSCALL_ERR(ENOENT);

    VfsStats St;
    VfsStat(Inode, &St);
    VfsInodeUnref(Inode);

    LinuxStat64 LSt;
    VfsStatToLinux(&St, &LSt);

    if (SyscallCopyToUser((VOID *)StatBufPtr, &LSt, sizeof(LSt)) != 0)
        return SYSCALL_ERR(EFAULT);
    return 0;
}

UINT64 SysStatHandler(UINT64 PathPtr, UINT64 StatBufPtr, UINT64 Unused) {
    (VOID)Unused;
    return SysNewFstatAtHandler((UINT64)(INT64)AT_FDCWD, PathPtr, StatBufPtr, 0);
}

UINT64 SysGetdents64Handler(UINT64 Fd, UINT64 DirpPtr, UINT64 Count) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    if (Count == 0) return SYSCALL_ERR(EINVAL);
    if (Count > 65536) Count = 65536;
    if (!IsUserPointer((VOID *)DirpPtr)) return SYSCALL_ERR(EFAULT);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E || E->Kind != FD_KIND_VFS) return SYSCALL_ERR(EBADF);

    VfsInode *Dir = E->File->FInode;
    if (Dir->IMode != FT_DIR) return SYSCALL_ERR(ENOTDIR);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Count);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    UINT64 Pos = E->Offset;
    UINT64 Used = 0;

    while (Used + 32 <= Count) {
        CHAR Name[NAME_MAX + 1];
        UINT32 NameLen = 0;
        UINT32 Type = 0;
        UINT64 SavePos = Pos;

        INT Rc = VfsReadDir(Dir, &Pos, Name, &NameLen, &Type);
        if (Rc != SUCCESS) break;

        if ((NameLen == 1 && Name[0] == '.') ||
            (NameLen == 2 && Name[0] == '.' && Name[1] == '.')) {
            continue;
        }

        UINT16 Reclen = (UINT16)(19 + NameLen + 1);
        Reclen = (Reclen + 7) & ~7;

        if (Used + Reclen > Count) {
            Pos = SavePos;
            break;
        }

        LinuxDirent64 *D = (LinuxDirent64 *)(KernelBuf + Used);
        D->d_ino    = 1;
        D->d_off    = (INT64)(Pos);
        D->d_reclen = Reclen;
        D->d_type   = (Type == FT_DIR)  ? 4 :
                      (Type == FT_REG_FILE) ? 8 : 0;
        MemCpy(D->d_name, Name, NameLen);
        D->d_name[NameLen] = '\0';

        Used += Reclen;
    }

    E->Offset = Pos;

    if (Used == 0) {
        MemoryFree(KernelBuf);
        return 0;
    }

    if (SyscallCopyToUser((VOID *)DirpPtr, KernelBuf, Used) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }

    MemoryFree(KernelBuf);
    return Used;
}