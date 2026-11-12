#pragma once

#include <Scheduler.h>
#include <Types.h>
#include <User.h>

/* Returns TRUE if the task runs as root (euid == 0). */
STATIC INLINE BOOL CredIsRoot(Task *T) {
    if (!T) return FALSE;
    return T->Euid == 0;
}

/* Returns TRUE if the task's euid is Uid. */
STATIC INLINE BOOL CredIsOwner(Task *T, UINT32 Uid) {
    if (!T) return FALSE;
    return T->Euid == Uid;
}

/* Returns TRUE if any of the task's groups matches Gid. */
STATIC INLINE BOOL CredInGroup(Task *T, UINT32 Gid) {
    if (!T) return FALSE;
    if (T->Egid == Gid) return TRUE;
    for (UINT32 I = 0; I < T->GroupCount; I++) {
        if (T->Groups[I] == Gid) return TRUE;
    }
    return FALSE;
}

/*
 * Checks read/write/exec access to a file, given its mode and owner.
 *
 * Mode layout (same as Unix):
 *   bits 0..2  — other
 *   bits 3..5  — group
 *   bits 6..8  — owner
 *
 * r = 4, w = 2, x = 1.
 *
 * Returns TRUE if access is allowed.
 */
BOOL CredCanAccess(Task *T, UINT32 FileUid, UINT32 FileGid,
                   UINT32 Mode, UINT32 Want);

/* Sets real/effective/saved uid. Only root may change Uid.
 * Returns SUCCESS or PERMISSION_DENIED. */
INT CredSetUid(Task *T, UINT32 Uid);
INT CredSetGid(Task *T, UINT32 Gid);
