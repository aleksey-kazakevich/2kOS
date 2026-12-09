#include <Security/LoginConf.h>
#include <Limine/LimineParse.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <CfgParse.h>
#include <Fs/Vfs.h>
#include <Return.h>

#define LOGIN_CONF_PATH "/etc/login.conf"

STATIC LoginEchoMode GEchoMode = LOGIN_ECHO_NO;
STATIC BOOL          GInitialized = FALSE;

VOID LoginConfInit(VOID) {
    if (GInitialized) return;
    GEchoMode = LOGIN_ECHO_NO;
    GInitialized = TRUE;
}

BOOL LoginConfEchoFromString(CONST CHAR *Str, LoginEchoMode *Out) {
    if (!Str || !Out) return FALSE;
    if (StrCaseCmp(Str, "no") == 0)  { *Out = LOGIN_ECHO_NO;   return TRUE; }
    if (StrCaseCmp(Str, "*") == 0)   { *Out = LOGIN_ECHO_STAR; return TRUE; }
    if (StrCaseCmp(Str, "yes") == 0) { *Out = LOGIN_ECHO_YES;  return TRUE; }
    RETURN(FALSE);
}

CONST CHAR *LoginConfEchoName(LoginEchoMode Mode) {
    switch (Mode) {
        case LOGIN_ECHO_NO:   return "no";
        case LOGIN_ECHO_STAR: return "*";
        case LOGIN_ECHO_YES:  return "yes";
        default:              return "?";
    }
}

/* Parse one "Key=Value" line. Comments (# or ;) and blanks are ignored. */
STATIC VOID LoginConfParseLine(CHAR *Line) {
    /* Trim right */
    USIZE L = StrLen(Line);
    while (L > 0 && (Line[L-1] == ' ' || Line[L-1] == '\t' ||
                     Line[L-1] == '\r' || Line[L-1] == '\n')) {
        Line[--L] = '\0';
    }

    /* Trim left */
    CHAR *P = Line;
    while (*P == ' ' || *P == '\t') P++;
    if (!*P || *P == '#' || *P == ';') RETURN();

    CHAR *Eq = StrChr(P, '=');
    if (!Eq) RETURN();

    *Eq = '\0';
    CHAR *Key = P;
    CHAR *Val = Eq + 1;

    /* Trim right of key */
    L = StrLen(Key);
    while (L > 0 && (Key[L-1] == ' ' || Key[L-1] == '\t')) Key[--L] = '\0';

    /* Trim left of value */
    while (*Val == ' ' || *Val == '\t') Val++;

    /* Trim right of value */
    L = StrLen(Val);
    while (L > 0 && (Val[L-1] == ' ' || Val[L-1] == '\t' ||
                     Val[L-1] == '\r' || Val[L-1] == '\n')) {
        Val[--L] = '\0';
    }

    /* Strip surrounding quotes. */
    L = StrLen(Val);
    if (L >= 2 && ((Val[0] == '"'  && Val[L-1] == '"') ||
                   (Val[0] == '\'' && Val[L-1] == '\''))) {
        Val[L-1] = '\0';
        Val++;
    }

    if (StrCaseCmp(Key, "PasswordEcho") == 0) {
        LoginEchoMode Mode;
        if (LoginConfEchoFromString(Val, &Mode)) {
            GEchoMode = Mode;
        } else {
            StdWarnPrintf("login.conf: bad PasswordEcho '%s' "
                          "(expected no, *, or yes)\n", Val);
        }
    } else {
        StdWarnPrintf("login.conf: unknown key '%s'\n", Key);
    }
}

VOID LoginConfLoad(VOID) {
    if (!GInitialized) LoginConfInit();
    GEchoMode = LOGIN_ECHO_NO;
    
    if (!VfsRootInode) {
        StdWarnPrintf("login.conf: VFS not ready, using defaults\n");
        RETURN();
    }
    
    /* Try to parse via cfgparse */
    CHAR Value[64];
    INT Rc = CfgParseRun("/etc/login.conf", "PasswordEcho", Value, sizeof(Value));
    
    if (Rc != SUCCESS) {
        /* Fallback: try Limine module */
        struct limine_file *Mod = LimineFindModuleByString("login.conf");
        if (!Mod) Mod = LimineFindModuleByPath("login.conf");
        if (Mod && Mod->address && Mod->size > 0) {
            /* Parse directly from buffer */
            CHAR *Buf = (CHAR *)MemoryAllocate((USIZE)Mod->size + 1);
            if (Buf) {
                MemCpy(Buf, (CONST VOID *)Mod->address, Mod->size);
                Buf[Mod->size] = '\0';
                CHAR *Save = NULLPTR;
                CHAR *Line = StrTokR(Buf, "\n", &Save);
                while (Line) {
                    LoginConfParseLine(Line);
                    Line = StrTokR(NULLPTR, "\n", &Save);
                }
                MemoryFree(Buf);
            }
            StdOutPrintf("login.conf: loaded from Limine module\n");
            return;
        }
        StdOutPrintf("login.conf: %s not found, using defaults\n", LOGIN_CONF_PATH);
        RETURN();
    }
    
    /* Parse the value */
    LoginEchoMode Mode;
    if (LoginConfEchoFromString(Value, &Mode)) {
        GEchoMode = Mode;
    } else {
        StdWarnPrintf("login.conf: bad PasswordEcho '%s'\n", Value);
    }
}

LoginEchoMode LoginConfGetPasswordEcho(VOID) {
    if (!GInitialized) return LOGIN_ECHO_NO;
    RETURN(GEchoMode);
}

VOID LoginConfSetPasswordEcho(LoginEchoMode Mode) {
    if (!GInitialized) LoginConfInit();
    GEchoMode = Mode;
}

VOID LoginConfDump(VOID) {
    StdOutPrintf("login.conf: PasswordEcho=%s\n", LoginConfEchoName(GEchoMode));
}