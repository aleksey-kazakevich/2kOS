#include <Security/Session.h>
#include <Lib/Console.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Scheduler.h>
#include <Basecon.h>
#include <CmdLine.h>
#include <Fs/Vfs.h>
#include <Return.h>
#include <Asm/Io.h>
#include <Fatal.h>
#include <User.h>
#include <Cred.h>

#define SESSION_MAX_FAILS     5
#define SESSION_LOCKOUT_MS    30000
#define SESSION_FAIL_DELAY_MS 1500
#define SESSION_POLL_MS       50

STATIC VOLATILE UINT32 GLoggedIn   = 0;
STATIC VOLATILE UINT32 GSessionUid = UID_ROOT;
STATIC VOLATILE UINT32 GSessionGid = GID_ROOT;

STATIC UINT32 GFailCount = 0;
STATIC UINT64 GLockoutUntilMs = 0;

EXTERN(VOID, CmdBaseconHandler(CONST CHAR *Input, VOID *UserData));

STATIC UINT64 SessionNowMs(VOID) {
    UINT32 Tpm = TimerTicksPerMs();
    if (Tpm == 0) Tpm = 1;
    return TimerTicks() / Tpm;
}

STATIC BOOL SessionPrompt(CONST CHAR *Prompt, CHAR *Out,
                          UINT32 MaxLen, BOOL Echo) {
    return BaseconReadLine(Prompt, Out, MaxLen, Echo);
}

/* -------------------------------------------------------------------------
 * Anti-bruteforce wrapper around UserCheckPassword.
 *
 * - 5 wrong passwords in a row => 30 second lockout.
 * - Constant-time-ish dummy hash on unknown user to avoid username probing.
 * - Sleeps SESSION_FAIL_DELAY_MS after every failure (rate limit).
 * ------------------------------------------------------------------------- */
STATIC INT SessionAuth(CONST CHAR *Name, CONST CHAR *Pass) {
    UINT64 Now = SessionNowMs();
    if (Now < GLockoutUntilMs) {
        RETURN(BUSY);
    }

    INT Rc = UserCheckPassword(Name, Pass);

    if (Rc == SUCCESS) {
        GFailCount = 0;
        RETURN(SUCCESS);
    }

    /* Delay every failure — 1.5 s per attempt is enough to make
     * keyboard bruteforce impractical without annoying a real user
     * who mistyped. */
    TimerMdelay(SESSION_FAIL_DELAY_MS);

    if (++GFailCount >= SESSION_MAX_FAILS) {
        GLockoutUntilMs = SessionNowMs() + SESSION_LOCKOUT_MS;
        GFailCount = 0;
        StdErrPrintf("session: too many failures, locked for %u s\n",
                     (UINT32)(SESSION_LOCKOUT_MS / 1000));
    }
    return PERMISSION_DENIED;
}

/* -------------------------------------------------------------------------
 * Apply a user's credentials to the given task and to the session state.
 * This is the only place that should mutate Task.Uid/Gid/Euid/...
 * outside of setuid(2) and the login/su/sudo commands.
 * ------------------------------------------------------------------------- */
STATIC VOID SessionApplyUser(Task *T, CONST User *U) {
    if (!T || !U) return;

    T->Uid  = U->Uid;
    T->Gid  = U->Gid;
    T->Euid = U->Uid;
    T->Egid = U->Gid;
    T->Suid = U->Uid;
    T->Sgid = U->Gid;

    UINT32 N = UserGetGroups(U->Uid, T->Groups, USER_MAX_GROUPS_PER_TASK);
    if (N == 0) {
        N = 1;
        T->Groups[0] = U->Gid;
    }
    T->GroupCount = N;

    UserSetCurrent(U->Uid, U->Gid);

    __atomic_store_n(&GSessionUid, U->Uid, __ATOMIC_RELAXED);
    __atomic_store_n(&GSessionGid, U->Gid, __ATOMIC_RELAXED);
    __atomic_store_n(&GLoggedIn, 1, __ATOMIC_RELAXED);
}

STATIC VOID SessionDropPrivileges(VOID) {
    Task *T = GetCurrentTask();
    if (T) {
        T->Uid  = UID_ROOT;
        T->Gid  = GID_ROOT;
        T->Euid = UID_ROOT;
        T->Egid = GID_ROOT;
        T->Suid = UID_ROOT;
        T->Sgid = GID_ROOT;
        T->GroupCount = 1;
        T->Groups[0] = GID_ROOT;
    }
    UserSetCurrent(UID_ROOT, GID_ROOT);
    __atomic_store_n(&GSessionUid, UID_ROOT, __ATOMIC_RELAXED);
    __atomic_store_n(&GSessionGid, GID_ROOT, __ATOMIC_RELAXED);
    __atomic_store_n(&GLoggedIn, 0, __ATOMIC_RELAXED);
}

/* -------------------------------------------------------------------------
 * Change to the user's home directory, if it exists.
 * Falls back to namespace root.
 * ------------------------------------------------------------------------- */
STATIC VOID SessionChdirHome(CONST User *U) {
    if (!U || !U->Home[0] || !VfsRootInode) return;

    VfsInode *Home = NULLPTR;
    if (VfsWalk(VfsRootInode, U->Home, &Home) == SUCCESS) {
        if (Home->IMode == FT_DIR) {
            VfsInode *Old = VfsCurrentDir;
            VfsCurrentDir = Home;
            /* Home already has refcount 1 from VfsWalk. */
            if (Old) VfsInodeUnref(Old);
            VfsUpdateCurrentPath();
            return;
        }
        VfsInodeUnref(Home);
    }

    /* Home missing — go to namespace root. */
    VfsCd(&VfsCurrentDir, "/");
}

/* -------------------------------------------------------------------------
 * One login attempt. Returns TRUE and sets *OutUser on success.
 * Loops internally until success or until SessionRequestLogout is
 * not expected (we only ever leave on success).
 * ------------------------------------------------------------------------- */
STATIC BOOL SessionLogin(CONST User **OutUser) {
    CHAR Name[USER_NAME_MAX];
    CHAR Pass[256];

    for (;;) {
        UINT64 Now = SessionNowMs();
        if (Now < GLockoutUntilMs) {
            UINT32 WaitS = (UINT32)((GLockoutUntilMs - Now) / 1000) + 1;
            StdOutPrintf("system locked, try again in %u s\n", WaitS);
            TimerSleep(1000);
            continue;
        }

        if (!SessionPrompt("\n2kOS login: ", Name, sizeof(Name), TRUE)) {
            TimerSleep(500);
            continue;
        }
        if (Name[0] == '\0') continue;

        if (!SessionPrompt("\nPassword: ", Pass, sizeof(Pass), FALSE)) {
            SecureMemZero(Pass, sizeof(Pass));
            continue;
        }

        CONST User *U = UserFindByName(Name);
        if (!U) {
            /* Dummy hash so that unknown-user and wrong-password
             * take the same time. Do not reveal that the user
             * does not exist. */
            UserCheckPassword("__nobody__", Pass);
            SecureMemZero(Pass, sizeof(Pass));
            StdErrPrintf("\nLogin incorrect\n");
            TimerMdelay(SESSION_FAIL_DELAY_MS);
            continue;
        }

        INT Rc = SessionAuth(Name, Pass);
        SecureMemZero(Pass, sizeof(Pass));

        if (Rc == SUCCESS) {
            *OutUser = U;
            return TRUE;
        }

        if (Rc == BUSY) {
            /* Race: lockout was triggered between our check and
             * the call. Loop, the top of the loop will show
             * "system locked". */
            continue;
        }

        StdErrPrintf("\nLogin incorrect\n");
    }
}

STATIC BOOL SessionRecoveryMode(VOID) {
    return CmdLineIsFlagSet("recovery") || CmdLineIsFlagSet("RECOVERY");
}

STATIC VOID SessionRunRootShell(CONST CHAR *Reason) {
    StdWarnPrintf("session: %s\n", Reason);
    StdWarnPrintf("session: running as root without login.\n");
    StdWarnPrintf("session: run 'user setuproot' to set the root password, "
                  "or 'user passwd root' to change it.\n\n");

    Task *T = GetCurrentTask();
    if (T) {
        T->Uid  = T->Euid = T->Suid = UID_ROOT;
        T->Gid  = T->Egid = T->Sgid = GID_ROOT;
        T->GroupCount = 1;
        T->Groups[0] = GID_ROOT;
    }
    UserSetCurrent(UID_ROOT, GID_ROOT);

    BaseconSetInputCallback(CmdBaseconHandler, NULLPTR);
    BaseconInputStart();

    while (BaseconIsInputMode() && !BaseconIsShutdown()) {
        TimerSleep(SESSION_POLL_MS);
    }
    if (BaseconIsShutdown()) {
        SessionDropPrivileges();
        TaskExit(0);
    }
    SessionDropPrivileges();
    StdOutPrintf("\nRoot shell exited.\n\n");
}

STATIC VOID SessionThread(VOID) {
    for (;;) {
	extern BOOL BaseconEnabled;
        extern Basecon GBasecon;
	COMLOG("[3] session loop: BaseconEnabled=%d init=%d",
     BaseconEnabled, GBasecon.Initialized);

        BaseconInputEnd();
        BaseconClear();

        /* 1. Recovery flag -> always root shell. */
        if (SessionRecoveryMode()) {
            SessionRunRootShell("RECOVERY MODE (cmdline flag 'recovery')");
            continue;
        }

        /* 2. No shadow at all -> bootstrap root shell. */
        if (!UserAnyPasswordSet()) {
            SessionRunRootShell("no password database yet (bootstrap)");
            continue;
        }

        /* 3. Normal login. */
        CONST User *U = NULLPTR;
        if (!SessionLogin(&U)) {
            TimerSleep(1000);
            continue;
        }

        SessionApplyUser(GetCurrentTask(), U);
        SessionChdirHome(U);

        StdOutPrintf("\nWelcome, %s (uid=%u, gid=%u)\n\n",
                     U->Name, U->Uid, U->Gid);

        BaseconSetInputCallback(CmdBaseconHandler, NULLPTR);
        BaseconInputStart();

        while (BaseconIsInputMode() && !BaseconIsShutdown()) {
            TimerSleep(SESSION_POLL_MS);
        }

        if (BaseconIsShutdown()) {
            SessionDropPrivileges();
            TaskExit(0);
        }

        SessionDropPrivileges();
        StdOutPrintf("\nLogged out.\n\n");
    }
}

VOID SessionStart(VOID) {
    INT Pid = TaskCreate(SessionThread, KSTACK_SIZE, "ksession");
    if (Pid < 0) {
        Fatal("session: cannot start ksession");
    }
}

VOID SessionRequestLogout(VOID) {
    BaseconInputEnd();
}

BOOL SessionIsLoggedIn(VOID) {
    return __atomic_load_n(&GLoggedIn, __ATOMIC_RELAXED) != 0;
}

UINT32 SessionGetUid(VOID) {
    return __atomic_load_n(&GSessionUid, __ATOMIC_RELAXED);
}

UINT32 SessionGetGid(VOID) {
    return __atomic_load_n(&GSessionGid, __ATOMIC_RELAXED);
}