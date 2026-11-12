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

INT CmdLoginHandler(INT ArgC, const CHAR *ArgV[]) {
    Task *Cur = GetCurrentTask();
    if (!Cur) {
        StdErrPrintf("login: no current task\n");
        return -1;
    }

    CHAR NameBuf[USER_NAME_MAX];
    CHAR PassBuf[256];

    const CHAR *Name;
    if (ArgC >= 2) {
        StrnCpy(NameBuf, ArgV[1], sizeof(NameBuf) - 1);
        NameBuf[sizeof(NameBuf) - 1] = '\0';
        Name = NameBuf;
    } else {
        if (!PromptLine("login: ", NameBuf, sizeof(NameBuf), TRUE)) return -1;
        Name = NameBuf;
    }

    const User *U = UserFindByName(Name);
    if (!U) {
        StdErrPrintf("login: unknown user\n");
        return -1;
    }

    if (!PromptLine("Password: ", PassBuf, sizeof(PassBuf), FALSE)) return -1;

    INT Rc = UserCheckPassword(Name, PassBuf);

    volatile UINT8 *V = (volatile UINT8 *)PassBuf;
    for (USIZE I = 0; I < sizeof(PassBuf); I++) V[I] = 0;

    if (Rc != SUCCESS) {
        StdErrPrintf("login: incorrect password\n");
        return -1;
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

    StdOutPrintf("Welcome, %s (uid=%u gid=%u)\n", U->Name, U->Uid, U->Gid);
    return 0;
}

INT CmdLoginRegister(VOID) {
    return CmdRegisterBuiltin("login", "Log in as a user", CmdLoginHandler);
}
