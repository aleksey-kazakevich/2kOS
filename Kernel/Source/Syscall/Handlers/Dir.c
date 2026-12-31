#include <Syscall/Internal.h>
#include <Lib/String.h>
#include <Fs/FdTable.h>
#include <KObj/KObj.h>
#include <KObj/Shm.h>
#include <Fs/Vfs.h>
#include <Return.h>
#include <Errno.h>

/* ============================================================================
* POSIX SHM unlink helper (internal)
*
* Handles unlink() calls on paths like "/Device/Shm/<name>".
* The KObj is removed from the namespace; the ShmBacking survives
* until the last fd/mmap reference is dropped.
* ========================================================================== */
STATIC UINT64 SysShmUnlinkInternal(CONST CHAR *ShmName) {
    if (!ShmName || !ShmName[0]) return SYSCALL_ERR(EINVAL);

    KObj *ShmDir = KObjFindByPath("\\Device\\Shm");
    if (!ShmDir) return SYSCALL_ERR(ENOENT);

    KObj *Obj = KObjFindByPathRelative(ShmDir, ShmName);
    KObjUnref(ShmDir);
    if (!Obj) return SYSCALL_ERR(ENOENT);

    /*
     * Obj has RefCount >= 2: 1 from the tree + 1 from our lookup.
     * KObjDestroy drops the tree ref (RefCount -> 1, KObj stays in tree).
     * Then our KObjUnref drops the lookup ref (RefCount -> 0),
     * which triggers ShmKObjDestroy -> ShmBackingRelease.
     */
    KObjDestroy(Obj);
    KObjUnref(Obj);

    return 0;
}

/* ============================================================================
* getcwd / chdir / fchdir / mkdir / mkdirat / rmdir / unlink / unlinkat
* ========================================================================== */

UINT64 SysGetcwdHandler(UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->Cwd) return SYSCALL_ERR(EINVAL);
    if (Size == 0) return SYSCALL_ERR(EINVAL);

    CHAR KernelPath[PATH_MAX];
    INT Rc = VfsBuildPath(Cur->Cwd, KernelPath, sizeof(KernelPath));
    if (Rc != SUCCESS) return SYSCALL_ERR(EIO);

    INT Err = SyscallCopyPathToUser(KernelPath, (CHAR *)BufPtr, (USIZE)Size);
    if (Err < 0) return SYSCALL_ERR(-Err);
    return BufPtr;
}

UINT64 SysChdirHandler(UINT64 PathPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(ESRCH);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *BaseDir = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
    if (!BaseDir) return SYSCALL_ERR(ENOENT);

    VfsInode *NewDir = NULLPTR;
    Rc = VfsWalk(BaseDir, Path, &NewDir);
    if (Rc != SUCCESS) {
        switch (Rc) {
        case NOT_FOUND: return SYSCALL_ERR(ENOENT);
        case NO_MEMORY: return SYSCALL_ERR(ENOMEM);
        default:        return SYSCALL_ERR(ENOTDIR);
        }
    }
    if (NewDir->IMode != FT_DIR) {
        VfsInodeUnref(NewDir);
        return SYSCALL_ERR(ENOTDIR);
    }

    VfsInode *Old = Cur->Cwd;
    Cur->Cwd = NewDir;
    if (Old) VfsInodeUnref(Old);
    if (VfsCurrentDir) VfsInodeUnref(VfsCurrentDir);
    VfsCurrentDir = NewDir;
    VfsInodeRef(VfsCurrentDir);
    VfsUpdateCurrentPath();
    return 0;
}

UINT64 SysFchdirHandler(UINT64 Fd) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(ESRCH);

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)Fd);
    if (!E || E->Kind != FD_KIND_VFS) return SYSCALL_ERR(EBADF);
    if (E->File->FInode->IMode != FT_DIR) return SYSCALL_ERR(ENOTDIR);

    VfsInode *NewDir = E->File->FInode;
    VfsInodeRef(NewDir);

    VfsInode *Old = Cur->Cwd;
    Cur->Cwd = NewDir;
    if (Old) VfsInodeUnref(Old);
    if (VfsCurrentDir) VfsInodeUnref(VfsCurrentDir);
    VfsCurrentDir = NewDir;
    VfsInodeRef(VfsCurrentDir);
    VfsUpdateCurrentPath();
    return 0;
}

UINT64 SysMkdirHandler(UINT64 PathPtr, UINT64 Mode) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *Base = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
    if (!Base) return SYSCALL_ERR(ENOENT);

    VfsInode *NewDir = NULLPTR;
    Rc = VfsMkdir(Base, Path, (UINT32)Mode, &NewDir);
    if (Rc != SUCCESS) {
        switch (Rc) {
        case ALREADY_EXISTS:  return SYSCALL_ERR(EEXIST);
        case NO_MEMORY:       return SYSCALL_ERR(ENOMEM);
        case NOT_FOUND:       return SYSCALL_ERR(ENOENT);
        case INCORRECT_VALUE: return SYSCALL_ERR(ENOTDIR);
        default:              return SYSCALL_ERR(EIO);
        }
    }
    VfsInodeUnref(NewDir);
    return 0;
}

UINT64 SysMkdirAtHandler(UINT64 DirFd, UINT64 PathPtr, UINT64 Mode) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *Base = SyscallResolveDirBase((INT)DirFd);
    if (!Base) return SYSCALL_ERR(EBADF);

    VfsInode *NewDir = NULLPTR;
    Rc = VfsMkdir(Base, Path, (UINT32)Mode, &NewDir);
    VfsInodeUnref(Base);
    if (Rc != SUCCESS) {
        switch (Rc) {
        case ALREADY_EXISTS:  return SYSCALL_ERR(EEXIST);
        case NO_MEMORY:       return SYSCALL_ERR(ENOMEM);
        case NOT_FOUND:       return SYSCALL_ERR(ENOENT);
        case INCORRECT_VALUE: return SYSCALL_ERR(ENOTDIR);
        default:              return SYSCALL_ERR(EIO);
        }
    }
    VfsInodeUnref(NewDir);
    return 0;
}

UINT64 SysRmdirHandler(UINT64 PathPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *Base = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
    if (!Base) return SYSCALL_ERR(ENOENT);

    Rc = VfsRmdir(Base, Path);
    if (Rc != SUCCESS) {
        switch (Rc) {
        case NOT_FOUND:       return SYSCALL_ERR(ENOENT);
        case INCORRECT_VALUE: return SYSCALL_ERR(ENOTEMPTY);
        default:              return SYSCALL_ERR(EIO);
        }
    }
    return 0;
}

UINT64 SysUnlinkHandler(UINT64 PathPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    /* ---- POSIX SHM interception ---- */
    if (StrnCmp(Path, "/Device/Shm/", 12) == 0) {
        return SysShmUnlinkInternal(Path + 12);
    }

    /* ---- Normal VFS unlink ---- */
    VfsInode *Base = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
    if (!Base) return SYSCALL_ERR(ENOENT);

    Rc = VfsUnlink(Base, Path);
    if (Rc != SUCCESS) {
        switch (Rc) {
        case NOT_FOUND:       return SYSCALL_ERR(ENOENT);
        case INCORRECT_VALUE: return SYSCALL_ERR(EISDIR);
        default:              return SYSCALL_ERR(EIO);
        }
    }
    return 0;
}

UINT64 SysUnlinkAtHandler(UINT64 DirFd, UINT64 PathPtr, UINT64 Flags) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    CHAR Path[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    VfsInode *Base = SyscallResolveDirBase((INT)DirFd);
    if (!Base) return SYSCALL_ERR(EBADF);

    if (Flags & AT_REMOVEDIR) {
        Rc = VfsRmdir(Base, Path);
    } else {
        Rc = VfsUnlink(Base, Path);
    }
    VfsInodeUnref(Base);
    if (Rc != SUCCESS) {
        switch (Rc) {
        case NOT_FOUND:       return SYSCALL_ERR(ENOENT);
        case INCORRECT_VALUE: return SYSCALL_ERR(Flags & AT_REMOVEDIR ? ENOTEMPTY : EISDIR);
        default:              return SYSCALL_ERR(EIO);
        }
    }
    return 0;
}