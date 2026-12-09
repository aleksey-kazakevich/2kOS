#include <Syscall/Internal.h>
#include <Lib/String.h>
#include <User.h>

/* ============================================================================
 * getuid / geteuid / getgid / getegid / setuid / setgid
 * + 2kOS-specific user management
 * ========================================================================== */

UINT64 SysGetUidHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    return (UINT64)Cur->Uid;
}

UINT64 SysGetEuidHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    return (UINT64)Cur->Euid;
}

UINT64 SysGetGidHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    return (UINT64)Cur->Gid;
}

UINT64 SysGetEgidHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    return (UINT64)Cur->Egid;
}

UINT64 SysSetUidHandler(UINT64 NewUid) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    uid_t Uid = (uid_t)NewUid;

    if (Cur->Euid == 0) {
        Cur->Uid  = Uid;
        Cur->Euid = Uid;
        Cur->Suid = Uid;
        return SUCCESS;
    }

    if (Uid == Cur->Uid || Uid == Cur->Suid) {
        Cur->Euid = Uid;
        return SUCCESS;
    }

    return SYSCALL_ERR(EPERM);
}

UINT64 SysSetGidHandler(UINT64 NewGid) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);

    gid_t Gid = (gid_t)NewGid;

    if (Cur->Euid == 0) {
        Cur->Gid  = Gid;
        Cur->Egid = Gid;
        Cur->Sgid = Gid;
        return SUCCESS;
    }

    if (Gid == Cur->Gid || Gid == Cur->Sgid) {
        Cur->Egid = Gid;
        return SUCCESS;
    }

    return SYSCALL_ERR(EPERM);
}

/* ---- 2kOS-specific user management ---- */

UINT64 Sys2KosGetPwUidHandler(UINT64 Uid, UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Size < sizeof(User)) return SYSCALL_ERR(EINVAL);
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);

    User U;
    INT Rc = UserSnapshotByUid((uid_t)Uid, &U);
    if (Rc != SUCCESS) {
        if (Rc == NOT_FOUND) return SYSCALL_ERR(ENOENT);
        return SYSCALL_ERR(EINVAL);
    }
    if (SyscallCopyToUser((VOID *)BufPtr, &U, sizeof(U)) != 0) {
        return SYSCALL_ERR(EFAULT);
    }
    return sizeof(User);
}

UINT64 Sys2KosGetPwNamHandler(UINT64 NamePtr, UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Size < sizeof(User)) return SYSCALL_ERR(EINVAL);
    if (!IsUserPointer((VOID *)BufPtr) || !IsUserPointer((VOID *)NamePtr)) {
        return SYSCALL_ERR(EFAULT);
    }

    CHAR Name[USER_NAME_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)NamePtr,
                                              Name, sizeof(Name));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    User U;
    Rc = UserSnapshotByName(Name, &U);
    if (Rc != SUCCESS) {
        if (Rc == NOT_FOUND) return SYSCALL_ERR(ENOENT);
        return SYSCALL_ERR(EINVAL);
    }
    if (SyscallCopyToUser((VOID *)BufPtr, &U, sizeof(U)) != 0) {
        return SYSCALL_ERR(EFAULT);
    }
    return sizeof(User);
}

UINT64 Sys2KosCheckPassHandler(UINT64 NamePtr, UINT64 PassPtr) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    if (!IsUserPointer((VOID *)NamePtr) ||
        !IsUserPointer((VOID *)PassPtr)) {
        return SYSCALL_ERR(EFAULT);
    }

    CHAR Name[USER_NAME_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)NamePtr,
                                              Name, sizeof(Name));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    CHAR Pass[256];
    Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PassPtr,
                                          Pass, sizeof(Pass));
    if (Rc != 0) {
        volatile UINT8 *V = (volatile UINT8 *)Pass;
        for (USIZE I = 0; I < sizeof(Pass); I++) V[I] = 0;
        return SYSCALL_ERR((UINT64)(-Rc));
    }

    INT V = UserCheckPassword(Name, Pass);

    volatile UINT8 *Vp = (volatile UINT8 *)Pass;
    for (USIZE I = 0; I < sizeof(Pass); I++) Vp[I] = 0;

    switch (V) {
    case SUCCESS:           return 0;
    case NOT_FOUND:         return SYSCALL_ERR(ENOENT);
    case PERMISSION_DENIED: return SYSCALL_ERR(EPERM);
    default:                return SYSCALL_ERR(EINVAL);
    }
}

UINT64 Sys2KosGetCurrentUidHandler(VOID) {
    return (UINT64)UserGetCurrentUid();
}

UINT64 Sys2KosGetCurrentGidHandler(VOID) {
    return (UINT64)UserGetCurrentGid();
}

UINT64 Sys2KosSetCurrentUidHandler(UINT64 NewUid) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Cur->Euid != 0) return SYSCALL_ERR(EPERM);

    CONST User *U = UserFindByUid((uid_t)NewUid);
    if (!U) return SYSCALL_ERR(ENOENT);

    Cur->Uid  = U->Uid;
    Cur->Gid  = U->Gid;
    Cur->Euid = U->Uid;
    Cur->Egid = U->Gid;
    Cur->Suid = U->Uid;
    Cur->Sgid = U->Gid;
    UINT32 N = UserGetGroups(U->Uid, Cur->Groups, USER_MAX_GROUPS_PER_TASK);
    if (N == 0) { N = 1; Cur->Groups[0] = U->Gid; }
    Cur->GroupCount = N;

    UserSetCurrent(U->Uid, U->Gid);
    return 0;
}

UINT64 Sys2KosSetCurrentGidHandler(UINT64 NewGid) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Cur->Euid != 0) return SYSCALL_ERR(EPERM);

    CONST Group *G = GroupFindByGid((gid_t)NewGid);
    if (!G) return SYSCALL_ERR(ENOENT);

    Cur->Gid  = G->Gid;
    Cur->Egid = G->Gid;
    Cur->Sgid = G->Gid;

    UserSetCurrent(UserGetCurrentUid(), G->Gid);
    return 0;
}