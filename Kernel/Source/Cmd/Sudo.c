#include <Lib/Console.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Scheduler.h>
#include <Cmd/Sudo.h>
#include <Return.h>
#include <User.h>
#include <Cmd.h>

/*
 * sudo <command> [args...]
 *
 * Runs <command> as root for the duration of that command only. The
 * session user (UserGetCurrentUid) is NOT changed.
 *
 * Policy is read from /etc/sudoers (see User.h → Sudoers section).
 * The password to verify is the *caller's* password, not root's —
 * this is the Linux model: sudoers says "guest may run this as root",
 * and guest proves who they are with guest's own password.
 *
 * If /etc/sudoers is missing or has no matching rule, every non-root
 * sudo call is denied. Root bypasses sudoers entirely.
 */

INT CmdSudoHandler(INT ArgC, const CHAR *ArgV[]) {
    if (ArgC < 2) {
        StdErrPrintf("usage: sudo <command> [args...]\n");
        return -1;
    }

    Task *Cur = GetCurrentTask();
    if (!Cur) {
        StdErrPrintf("sudo: no current task\n");
        return -1;
    }

    uid_t SessionUid = UserGetCurrentUid();

    /* Root: no rules, no password. */
    if (SessionUid == 0) {
        return CmdExecuteParts(ArgC - 1, &ArgV[1]);
    }

    /* Resolve the command against sudoers. */
    SudoersResult Allowed = SudoersCheckByName(SessionUid, ArgV[1]);
    if (Allowed == SUDOERS_DENY && ArgV[1][0] == '/') {
        Allowed = SudoersCheck(SessionUid, ArgV[1]);
    }

    if (Allowed == SUDOERS_DENY) {
        StdErrPrintf("sudo: user is not allowed to run '%s'\n", ArgV[1]);
        return -1;
    }

    if (Allowed == SUDOERS_ALLOW) {
        const User *Self = UserFindByUid(SessionUid);
        if (!Self) {
            StdErrPrintf("sudo: session user (uid=%u) not found\n",
                          SessionUid);
            return -1;
        }

        CHAR PassBuf[256];
        if (!PromptLine("Password: ", PassBuf, sizeof(PassBuf), FALSE)) {
            return -1;
        }

        INT Rc = UserCheckPassword(Self->Name, PassBuf);

        volatile UINT8 *V = (volatile UINT8 *)PassBuf;
        for (USIZE I = 0; I < sizeof(PassBuf); I++) V[I] = 0;

        if (Rc != SUCCESS) {
            StdErrPrintf("sudo: incorrect password\n");
            return -1;
        }
    }
    /* SUDOERS_ALLOW_NOPASSWD — skip password. */

    /* Save creds, raise to root, run, restore. */
    UINT32 SaveUid        = Cur->Uid;
    UINT32 SaveGid        = Cur->Gid;
    UINT32 SaveEuid       = Cur->Euid;
    UINT32 SaveEgid       = Cur->Egid;
    UINT32 SaveSuid       = Cur->Suid;
    UINT32 SaveSgid       = Cur->Sgid;
    UINT32 SaveGroupCount = Cur->GroupCount;
    UINT32 SaveGroups[USER_MAX_GROUPS_PER_TASK];
    MemCpy(SaveGroups, Cur->Groups, sizeof(SaveGroups));

    Cur->Uid  = UID_ROOT;
    Cur->Gid  = GID_ROOT;
    Cur->Euid = UID_ROOT;
    Cur->Egid = GID_ROOT;
    Cur->Suid = UID_ROOT;
    Cur->Sgid = GID_ROOT;

    UINT32 N = UserGetGroups(UID_ROOT, Cur->Groups,
                             USER_MAX_GROUPS_PER_TASK);
    if (N == 0) { N = 1; Cur->Groups[0] = GID_ROOT; }
    Cur->GroupCount = N;

    INT Result = CmdExecuteParts(ArgC - 1, &ArgV[1]);

    Cur->Uid        = SaveUid;
    Cur->Gid        = SaveGid;
    Cur->Euid       = SaveEuid;
    Cur->Egid       = SaveEgid;
    Cur->Suid       = SaveSuid;
    Cur->Sgid       = SaveSgid;
    Cur->GroupCount = SaveGroupCount;
    MemCpy(Cur->Groups, SaveGroups, sizeof(SaveGroups));

    return Result;
}

INT CmdSudoRegister(VOID) {
    return CmdRegisterBuiltin("sudo",
                              "Run a command as root (see /etc/sudoers)",
                              CmdSudoHandler);
}
