#include <Lib/Console.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Scheduler.h>
#include <Cmd/Login.h>
#include <Return.h>
#include <Cred.h>
#include <User.h>
#include <Cmd.h>

/*
 * su [user]
 *
 * Switches the *session* user. Unlike sudo, this is a permanent change:
 * UserSetCurrent() is updated, so every new terminal and every new
 * prompt reflects the new user.
 *
 * Password rules:
 *   - If the current task is already root (Euid == 0), no password.
 *   - If the target is the current task's own uid, no password.
 *   - If sudoers grants `su` to the caller (SUDOERS_ALLOW_NOPASSWD),
 *     no password.
 *   - Otherwise, ask for the *target's* password.
 *
 * The root bypass is important: `sudo su` sets Cur->Euid = 0 for the
 * duration of one command, so the inner `su` skips the root prompt.
 * That is exactly the Linux `sudo su` / `sudo -i` behaviour.
 */

INT CmdSuHandler(INT ArgC, const CHAR *ArgV[]) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return -1;

    const CHAR *Target = (ArgC >= 2) ? ArgV[1] : "root";
    const User *U = UserFindByName(Target);
    if (!U) {
        StdErrPrintf("su: unknown user: %s\n", Target);
        return -1;
    }

    BOOL NeedPassword = FALSE;

    if (Cur->Euid != 0 && U->Uid != Cur->Euid) {
        /*
         * Optional: allow `su` without a password if sudoers says so
         * for this caller. Useful when the target user has no
         * password set, but the admin explicitly delegated `su`.
         */
        SudoersResult Delegated = SudoersCheckByName(Cur->Euid, "su");
        if (Delegated == SUDOERS_ALLOW_NOPASSWD) {
            NeedPassword = FALSE;
        } else {
            NeedPassword = TRUE;
        }
    }

    if (NeedPassword) {
        CHAR PassBuf[256];
        if (!PromptLine("Password: ", PassBuf, sizeof(PassBuf), FALSE)) {
            return -1;
        }

        INT Rc = UserCheckPassword(Target, PassBuf);

        volatile UINT8 *V = (volatile UINT8 *)PassBuf;
        for (USIZE I = 0; I < sizeof(PassBuf); I++) V[I] = 0;

        if (Rc != SUCCESS) {
            StdErrPrintf("su: incorrect password\n");
            return -1;
        }
    }

    Cur->Uid  = U->Uid;
    Cur->Gid  = U->Gid;
    Cur->Euid = U->Uid;
    Cur->Egid = U->Gid;
    Cur->Suid = U->Uid;
    Cur->Sgid = U->Gid;
    Cur->GroupCount = UserGetGroups(U->Uid, Cur->Groups,
                                    USER_MAX_GROUPS_PER_TASK);
    if (Cur->GroupCount == 0) {
        Cur->GroupCount = 1;
        Cur->Groups[0]  = U->Gid;
    }

    UserSetCurrent(U->Uid, U->Gid);

    StdOutPrintf("su: switched to %s (uid=%u)\n", U->Name, U->Uid);
    return 0;
}

INT CmdSuRegister(VOID) {
    return CmdRegisterBuiltin("su", "Switch user", CmdSuHandler);
}
