#include <Cred.h>
#include <Return.h>

BOOL CredCanAccess(Task *T, UINT32 FileUid, UINT32 FileGid,
                   UINT32 Mode, UINT32 Want) {
    if (!T) return FALSE;
    if (Want == 0) return TRUE;

    /* Root bypasses permission checks for read/write.
     * Execute still requires at least one x bit set. */
    if (T->Euid == 0) {
        if ((Want & (2 | 1)) != 0) {
            /* For exec, still require x bit for owner/group/other. */
            if ((Mode & 0111) != 0) return TRUE;
        }
        if ((Want & 4) != 0) return TRUE;
        if (Want == 2) return TRUE;   /* write */
    }

    UINT32 Bits;

    if (T->Euid == FileUid) {
        Bits = (Mode >> 6) & 7;
    } else if (CredInGroup(T, FileGid)) {
        Bits = (Mode >> 3) & 7;
    } else {
        Bits = Mode & 7;
    }

    return (Bits & Want) == Want;
}

INT CredSetUid(Task *T, UINT32 Uid) {
    if (!T) return NO_OBJECT;

    if (T->Euid == 0) {
        /* Root can set any uid. */
        T->Uid  = Uid;
        T->Euid = Uid;
        T->Suid = Uid;
        return SUCCESS;
    }

    /* Non-root can only set euid to real or saved uid. */
    if (Uid == T->Uid || Uid == T->Suid) {
        T->Euid = Uid;
        return SUCCESS;
    }
    return PERMISSION_DENIED;
}

INT CredSetGid(Task *T, UINT32 Gid) {
    if (!T) return NO_OBJECT;

    if (T->Euid == 0) {
        T->Gid  = Gid;
        T->Egid = Gid;
        T->Sgid = Gid;
        return SUCCESS;
    }

    if (Gid == T->Gid || Gid == T->Sgid) {
        T->Egid = Gid;
        return SUCCESS;
    }
    return PERMISSION_DENIED;
}
