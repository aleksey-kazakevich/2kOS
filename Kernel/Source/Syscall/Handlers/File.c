#include <Syscall/Internal.h>
#include <Network/Socket.h>
#include <Mem/Allocator.h>
#include <Linux/Fcntl.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Fs/FdTable.h>
#include <KObj/Shm.h>
#include <Fs/Pipe.h>
#include <Return.h>

STATIC EpollCtx *GEpollCtxs[256] = {0};
STATIC SpinLock GEpollLock;

/*
 * SysShmOpenInternal — handle open() on /Device/Shm/<name>.
 * Creates or opens a SHM KObj and installs an FD_KIND_SHM fd.
 */
STATIC UINT64 SysShmOpenInternal(Task *Cur, CONST CHAR *ShmName, UINT32 Flags) {
    if (!ShmName || !ShmName[0]) return SYSCALL_ERR(EINVAL);

    KObj *ShmDir = EnsureShmDir();
    if (!ShmDir) return SYSCALL_ERR(ENOENT);

    /* Check if already exists */
    KObj *Existing = KObjFindByPathRelative(ShmDir, ShmName);
    if (Existing) {
        if (Flags & O_EXCL) {
            KObjUnref(ShmDir);
            KObjUnref(Existing);
            return SYSCALL_ERR(EEXIST);
        }
        ShmBacking *B = (ShmBacking *)Existing->Private;
        if (!B) {
            KObjUnref(ShmDir);
            KObjUnref(Existing);
            return SYSCALL_ERR(ENODEV);
        }
        if (Flags & O_TRUNC) {
            ShmBackingResize(B, PAGE_SIZE);
        }
        INT Fd = FdInstallShm(&Cur->Fds, B, Flags);
        KObjUnref(ShmDir);
        KObjUnref(Existing);
        if (Fd < 0) return SYSCALL_ERR(EMFILE);
        return (UINT64)Fd;
    }

    if (!(Flags & O_CREAT)) {
        KObjUnref(ShmDir);
        return SYSCALL_ERR(ENOENT);
    }

    /* Create new SHM object with default size (1 page) */
    KObj *Obj = KObjCreateShm(ShmDir, ShmName, PAGE_SIZE);
    KObjUnref(ShmDir);
    if (!Obj) return SYSCALL_ERR(ENOMEM);

    ShmBacking *B = (ShmBacking *)Obj->Private;
    INT Fd = FdInstallShm(&Cur->Fds, B, Flags);
    /* Don't KObjUnref(Obj) — it stays in the tree until unlink */
    if (Fd < 0) {
        KObjDestroy(Obj);
        return SYSCALL_ERR(EMFILE);
    }
    return (UINT64)Fd;
}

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

    if (StrnCmp(Path, "/Device/Shm/", 12) == 0) {
        return SysShmOpenInternal(Cur, Path + 12, (UINT32)Flags);
    }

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

UINT64 SysFcntlHandler(UINT64 Fd, UINT64 Cmd, UINT64 Arg) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    
    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);
    
    switch ((UINT32)Cmd) {
        case F_GETFL:
            return (UINT64)E->Flags;
            
        case F_SETFL:
            E->Flags = (E->Flags & ~(O_NONBLOCK | O_APPEND)) | 
                       ((UINT32)Arg & (O_NONBLOCK | O_APPEND));
            return 0;
            
        default:
            return SYSCALL_ERR(EINVAL);
    }
}

UINT64 SysEpollCreateHandler(UINT64 Flags) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    
    EpollCtx *Ctx = (EpollCtx *)MemoryAllocate(sizeof(EpollCtx));
    if (!Ctx) return SYSCALL_ERR(ENOMEM);
    
    MemSet(Ctx, 0, sizeof(EpollCtx));
    SpinLockInit(&Ctx->Lock);
    ListInit(&Ctx->Waiters);
    
    UINTPTR F = SpinLockAcquireIrq(&GEpollLock);
    INT EpollFd = -1;
    for (INT I = 3; I < 256; I++) {
        if (!GEpollCtxs[I]) {
            GEpollCtxs[I] = Ctx;
            EpollFd = I;
            break;
        }
    }
    SpinLockReleaseIrq(&GEpollLock, F);
    
    if (EpollFd < 0) {
        MemoryFree(Ctx);
        return SYSCALL_ERR(EMFILE);
    }
    
    return (UINT64)EpollFd;
}

UINT64 SysEpollCtlHandler(UINT64 EpollFd, UINT64 Op, UINT64 Fd, UINT64 EventPtr) {
    if (EpollFd < 3 || EpollFd >= 256) return SYSCALL_ERR(EBADF);
    
    EpollCtx *Ctx = GEpollCtxs[EpollFd];
    if (!Ctx) return SYSCALL_ERR(EBADF);
    
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    
    // Verify that Fd is valid
    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);
    
    UINTPTR F = SpinLockAcquireIrq(&Ctx->Lock);
    
    switch ((UINT32)Op) {
        case EPOLL_CTL_ADD: {
            if (!IsUserPointer((VOID *)EventPtr)) {
                SpinLockReleaseIrq(&Ctx->Lock, F);
                return SYSCALL_ERR(EFAULT);
            }
            
            EpollEvent UserEvent;
            if (SyscallCopyFromUser(&UserEvent, (VOID *)EventPtr, sizeof(UserEvent)) != 0) {
                SpinLockReleaseIrq(&Ctx->Lock, F);
                return SYSCALL_ERR(EFAULT);
            }
            
            EpollItem *It = Ctx->Items;
            while (It) {
                if (It->Fd == (INT)Fd) {
                    SpinLockReleaseIrq(&Ctx->Lock, F);
                    return SYSCALL_ERR(EEXIST);
                }
                It = It->Next;
            }
            
            EpollItem *NewItem = (EpollItem *)MemoryAllocate(sizeof(EpollItem));
            if (!NewItem) {
                SpinLockReleaseIrq(&Ctx->Lock, F);
                return SYSCALL_ERR(ENOMEM);
            }
            
            NewItem->Fd = (INT)Fd;
            NewItem->Events = UserEvent.events;
            NewItem->Data = UserEvent.data;
            NewItem->Next = Ctx->Items;
            Ctx->Items = NewItem;
            Ctx->ItemCount++;
            break;
        }
        
        case EPOLL_CTL_MOD: {
            if (!IsUserPointer((VOID *)EventPtr)) {
                SpinLockReleaseIrq(&Ctx->Lock, F);
                return SYSCALL_ERR(EFAULT);
            }
            
            EpollEvent UserEvent;
            if (SyscallCopyFromUser(&UserEvent, (VOID *)EventPtr, sizeof(UserEvent)) != 0) {
                SpinLockReleaseIrq(&Ctx->Lock, F);
                return SYSCALL_ERR(EFAULT);
            }
            
            EpollItem *It = Ctx->Items;
            while (It) {
                if (It->Fd == (INT)Fd) {
                    It->Events = UserEvent.events;
                    It->Data = UserEvent.data;
                    SpinLockReleaseIrq(&Ctx->Lock, F);
                    return 0;
                }
                It = It->Next;
            }
            
            SpinLockReleaseIrq(&Ctx->Lock, F);
            return SYSCALL_ERR(ENOENT);
        }
        
        case EPOLL_CTL_DEL: {
            EpollItem **Prev = &Ctx->Items;
            EpollItem *It = Ctx->Items;
            
            while (It) {
                if (It->Fd == (INT)Fd) {
                    *Prev = It->Next;
                    MemoryFree(It);
                    Ctx->ItemCount--;
                    SpinLockReleaseIrq(&Ctx->Lock, F);
                    return 0;
                }
                Prev = &It->Next;
                It = It->Next;
            }
            
            SpinLockReleaseIrq(&Ctx->Lock, F);
            return SYSCALL_ERR(ENOENT);
        }
        
        default:
            SpinLockReleaseIrq(&Ctx->Lock, F);
            return SYSCALL_ERR(EINVAL);
    }
    
    SpinLockReleaseIrq(&Ctx->Lock, F);
    return 0;
}

UINT64 SysPollHandler(UINT64 FdsPtr, UINT64 Nfds, UINT64 Timeout) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)FdsPtr)) return SYSCALL_ERR(EFAULT);
    if (Nfds == 0) return 0;
    if (Nfds > 1024) return SYSCALL_ERR(EINVAL);
    
    PollFd *UserFds = (PollFd *)FdsPtr;
    PollFd *KernelFds = (PollFd *)MemoryAllocate(Nfds * sizeof(PollFd));
    if (!KernelFds) return SYSCALL_ERR(ENOMEM);
    
    if (SyscallCopyFromUser(KernelFds, UserFds, Nfds * sizeof(PollFd)) != 0) {
        MemoryFree(KernelFds);
        return SYSCALL_ERR(EFAULT);
    }
    
    UINT64 StartTime = TimerTicks();
    UINT64 TimeoutTicks = (Timeout == (UINT64)-1) ? 0 : TimerMsToTicks((UINT32)Timeout);
    
    while (1) {
        INT ReadyCount = 0;
        
        for (UINT32 I = 0; I < Nfds; I++) {
            KernelFds[I].revents = 0;
            
            if (KernelFds[I].fd < 0) continue;
            
            FdEntry *E = FdGet(&Cur->Fds, (UINT32)KernelFds[I].fd);
            if (!E) {
                KernelFds[I].revents = POLLNVAL;
                ReadyCount++;
                continue;
            }
            
            BOOL Readable = FALSE;
            BOOL Writable = FALSE;
            
            if (E->Kind == FD_KIND_SOCKET) {
                Socket *S = E->Sock;
                if (S && S->Ops) {
                    if (S->Ops->PollRead && (KernelFds[I].events & POLLIN)) {
                        Readable = S->Ops->PollRead(S);
                    }
                    if (S->Ops->PollWrite && (KernelFds[I].events & POLLOUT)) {
                        Writable = S->Ops->PollWrite(S);
                    }
                }
            } else if (E->Kind == FD_KIND_PIPE) {
				if (E->PipeEnd && E->PipeEnd->P) {
					Pipe *P = E->PipeEnd->P;

		       		UINTPTR PF = SpinLockAcquireIrq(&P->Lock);

					if (KernelFds[I].events & POLLIN) {
						if (E->PipeEnd->IsReader) {
						    Readable = (P->Count > 0);
						}
					}
					if (KernelFds[I].events & POLLOUT) {
						if (!E->PipeEnd->IsReader) {
						    Writable = (P->Count < P->Capacity) && (P->ReadOpen > 0);
						}
					}
					if (E->PipeEnd->IsReader && P->WriteOpen == 0) {
						KernelFds[I].revents |= POLLHUP;
					}

					SpinLockReleaseIrq(&P->Lock, PF);
				}
			} else if (E->Kind == FD_KIND_VFS) {
                Readable = TRUE;
                Writable = TRUE;
            }
            
            if (Readable)  KernelFds[I].revents |= POLLIN;
            if (Writable)  KernelFds[I].revents |= POLLOUT;
            
            if (KernelFds[I].revents != 0) ReadyCount++;
        }

        if (ReadyCount > 0) {
            if (SyscallCopyToUser(UserFds, KernelFds, Nfds * sizeof(PollFd)) != 0) {
                MemoryFree(KernelFds);
                return SYSCALL_ERR(EFAULT);
            }
            MemoryFree(KernelFds);
            return (UINT64)ReadyCount;
        }
        
		if (Timeout != (UINT64)-1) {
			UINT64 Now = TimerTicks();
			if (Now >= StartTime && (Now - StartTime) >= TimeoutTicks) {
				MemoryFree(KernelFds);
				return 0;
			}
		}
        
        TimerSleep(1);
    }
}

UINT64 SysEpollWaitHandler(UINT64 EpollFd, UINT64 EventsPtr, 
                           UINT64 MaxEvents, UINT64 Timeout) {
    if (EpollFd < 3 || EpollFd >= 256) return SYSCALL_ERR(EBADF);
    
    EpollCtx *Ctx = GEpollCtxs[EpollFd];
    if (!Ctx) return SYSCALL_ERR(EBADF);
    
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    
    if (!IsUserPointer((VOID *)EventsPtr)) return SYSCALL_ERR(EFAULT);
    if (MaxEvents == 0 || MaxEvents > 1024) return SYSCALL_ERR(EINVAL);
    
    EpollEvent *UserEvents = (EpollEvent *)EventsPtr;
    EpollEvent *KernelEvents = (EpollEvent *)MemoryAllocate(MaxEvents * sizeof(EpollEvent));
    if (!KernelEvents) return SYSCALL_ERR(ENOMEM);
    
    UINT64 StartTime = TimerTicks();
    UINT64 TimeoutTicks = (Timeout == (UINT64)-1) ? 0 : TimerMsToTicks((UINT32)Timeout);
    
    while (1) {
        UINT32 ReadyCount = 0;
        
        UINTPTR F = SpinLockAcquireIrq(&Ctx->Lock);
        
        EpollItem *It = Ctx->Items;
        while (It && ReadyCount < MaxEvents) {
            FdEntry *E = FdGet(&Cur->Fds, (UINT32)It->Fd);
            if (!E) {
                It = It->Next;
                continue;
            }
            
            UINT32 Revents = 0;
            
            if (E->Kind == FD_KIND_SOCKET && E->Sock && E->Sock->Ops) {
                if ((It->Events & EPOLLIN) && E->Sock->Ops->PollRead &&
                    E->Sock->Ops->PollRead(E->Sock)) {
                    Revents |= EPOLLIN;
                }
                if ((It->Events & EPOLLOUT) && E->Sock->Ops->PollWrite &&
                    E->Sock->Ops->PollWrite(E->Sock)) {
                    Revents |= EPOLLOUT;
                }
			} else if (E->Kind == FD_KIND_PIPE) {
				if (E->PipeEnd && E->PipeEnd->P) {
					Pipe *P = E->PipeEnd->P;

					UINTPTR PF = SpinLockAcquireIrq(&P->Lock);

					if ((It->Events & EPOLLIN) && E->PipeEnd->IsReader) {
						if (P->Count > 0) {
						    Revents |= EPOLLIN;
						}
					}
					if ((It->Events & EPOLLOUT) && !E->PipeEnd->IsReader) {
						if (P->Count < P->Capacity && P->ReadOpen > 0) {
						    Revents |= EPOLLOUT;
						}
					}
					// EPOLLHUP
					if (E->PipeEnd->IsReader && P->WriteOpen == 0) {
						Revents |= EPOLLHUP;
					}

					SpinLockReleaseIrq(&P->Lock, PF);
				}
			} else if (E->Kind == FD_KIND_VFS) {
                Revents = It->Events & (EPOLLIN | EPOLLOUT);
            }
            
            if (Revents != 0) {
                KernelEvents[ReadyCount].events = Revents;
                KernelEvents[ReadyCount].data = It->Data;
                ReadyCount++;
            }
            
            It = It->Next;
        }
        
        SpinLockReleaseIrq(&Ctx->Lock, F);
        
        if (ReadyCount > 0) {
            if (SyscallCopyToUser(UserEvents, KernelEvents, 
                                  ReadyCount * sizeof(EpollEvent)) != 0) {
                MemoryFree(KernelEvents);
                return SYSCALL_ERR(EFAULT);
            }
            MemoryFree(KernelEvents);
            return (UINT64)ReadyCount;
        }
        
		if (Timeout != (UINT64)-1) {
			UINT64 Now = TimerTicks();
			if (Now >= StartTime && (Now - StartTime) >= TimeoutTicks) {
				MemoryFree(KernelEvents);
				return 0;
			}
		}
        
        TimerSleep(1);
    }
}

/* ============================================================================
 * ftruncate(2) — Linux syscall 77
 *
 * For FD_KIND_SHM: resize the ShmBacking.
 * For VFS files: not supported yet (ENOSYS).
 * ========================================================================== */
UINT64 SysFtruncateHandler(UINT64 Fd, UINT64 Length) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E) return SYSCALL_ERR(EBADF);

    if (E->Kind == FD_KIND_SHM) {
        if (!(E->Flags & O_WRONLY) && !(E->Flags & O_RDWR))
            return SYSCALL_ERR(EINVAL);
        if (Length > (UINT64)SHM_MAX_PAGES * PAGE_SIZE)
            return SYSCALL_ERR(EFBIG);
        ShmBacking *Shm = E->Shm;
        if (!Shm) return SYSCALL_ERR(EBADF);
        INT Rc = ShmBackingResize(Shm, (UINT32)Length);
        if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
        return 0;
    }

    /* VFS file ftruncate — not implemented yet */
    return SYSCALL_ERR(ENOSYS);
}