#include <Mem/Allocator.h>
#include <Crypto/Sha256.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Time/Timer.h>
#include <Lib/StdIo.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Fs/Vfs.h>
#include <Return.h>
#include <User.h>

STATIC User  GUsers[USER_MAX_USERS];
STATIC UINT32 GUserCount = 0;

STATIC Group GGroups[USER_MAX_GROUPS];
STATIC UINT32 GGroupCount = 0;

typedef struct {
    CHAR Name[USER_NAME_MAX];
    CHAR Salt[USER_SALT_MAX];
    CHAR Hash[USER_HASH_MAX];
    BOOL Valid;
} ShadowEntry;

STATIC ShadowEntry GShadow[USER_MAX_USERS];
STATIC UINT32 GShadowCount = 0;

STATIC SpinLock GUserLock;

STATIC uid_t GCurrentUid = UID_ROOT;
STATIC gid_t GCurrentGid = GID_ROOT;

/* ============================================================================
 * Sudoers state
 * ============================================================================ */

#define SUDOERS_MAX_RULES   64
#define SUDOERS_MAX_CMDS    8
#define SUDOERS_PATH_LEN    128

typedef struct {
    CHAR Path[SUDOERS_PATH_LEN];
} SudoersCmd;

typedef struct {
    BOOL       Used;
    BOOL       AllUsers;
    uid_t      Uid;
    BOOL       RunAsRoot;
    BOOL       NoPasswd;
    BOOL       AllCmds;
    UINT32     CmdCount;
    SudoersCmd Cmds[SUDOERS_MAX_CMDS];
} SudoersRule;

STATIC SudoersRule GSudoersRules[SUDOERS_MAX_RULES];
STATIC UINT32      GSudoersRuleCount = 0;

/* ============================================================================
 * Helpers
 * ============================================================================ */

STATIC VOID HexEncode(CONST UINT8 *Data, USIZE Len, CHAR *Out) {
    STATIC CONST CHAR Hex[] = "0123456789abcdef";
    for (USIZE I = 0; I < Len; I++) {
        Out[I*2]   = Hex[Data[I] >> 4];
        Out[I*2+1] = Hex[Data[I] & 0xF];
    }
    Out[Len*2] = '\0';
}

STATIC BOOL HexDecodeNibble(CHAR C, UINT8 *Out) {
    if (C >= '0' && C <= '9') { *Out = C - '0'; return TRUE; }
    if (C >= 'a' && C <= 'f') { *Out = C - 'a' + 10; return TRUE; }
    if (C >= 'A' && C <= 'F') { *Out = C - 'A' + 10; return TRUE; }
    return FALSE;
}

/* ============================================================================
 * Built-in users / groups
 * ============================================================================ */

STATIC VOID AddUser(uid_t Uid, gid_t Gid, CONST CHAR *Name,
                    CONST CHAR *Home, CONST CHAR *Shell) {
    if (GUserCount >= USER_MAX_USERS) return;
    User *U = &GUsers[GUserCount++];
    U->Uid = Uid;
    U->Gid = Gid;
    StrnCpy(U->Name,  Name,  USER_NAME_MAX - 1);
    StrnCpy(U->Home,  Home,  USER_HOME_MAX - 1);
    StrnCpy(U->Shell, Shell, USER_SHELL_MAX - 1);
    U->Valid = TRUE;
}

STATIC VOID AddGroup(gid_t Gid, CONST CHAR *Name) {
    if (GGroupCount >= USER_MAX_GROUPS) return;
    Group *G = &GGroups[GGroupCount++];
    G->Gid = Gid;
    StrnCpy(G->Name, Name, USER_NAME_MAX - 1);
    G->MemberCount = 0;
    G->Valid = TRUE;
}

STATIC VOID RebuildBuiltins(VOID) {
    GUserCount = 0;
    GGroupCount = 0;

    AddUser(UID_ROOT, GID_ROOT, "root", "/root", "/bin/sh");
    AddUser(UID_NOBODY, GID_NOGROUP, "nobody", "/", "/bin/sh");

    AddGroup(GID_ROOT, "root");
    AddGroup(GID_NOGROUP, "nogroup");
}

VOID UserInit(VOID) {
    SpinLockInit(&GUserLock);

    GShadowCount = 0;
    MemSet(GShadow, 0, sizeof(GShadow));

    RebuildBuiltins();

    __atomic_store_n(&GCurrentUid, UID_ROOT, __ATOMIC_RELAXED);
    __atomic_store_n(&GCurrentGid, GID_ROOT, __ATOMIC_RELAXED);

    GSudoersRuleCount = 0;
    MemSet(GSudoersRules, 0, sizeof(GSudoersRules));
}

/* ============================================================================
 * Parsers
 * ============================================================================ */

STATIC uid_t ParseId(CONST CHAR *S) {
    uid_t V = 0;
    while (*S >= '0' && *S <= '9') {
        V = V * 10 + (*S - '0');
        S++;
    }
    return V;
}

STATIC VOID ParsePasswdLine(CHAR *Line) {
    CHAR *Fields[7] = {0};
    INT FieldCount = 0;
    CHAR *P = Line;

    while (*P && FieldCount < 7) {
        Fields[FieldCount++] = P;
        while (*P && *P != ':') P++;
        if (*P == ':') *P++ = '\0';
    }
    if (FieldCount < 7) return;

    uid_t Uid = ParseId(Fields[2]);
    gid_t Gid = ParseId(Fields[3]);

    for (UINT32 I = 0; I < GUserCount; I++) {
        if (GUsers[I].Uid == Uid) return;
    }

    AddUser(Uid, Gid, Fields[0], Fields[5], Fields[6]);
}

STATIC VOID ParseGroupLine(CHAR *Line) {
    CHAR *Fields[4] = {0};
    INT FieldCount = 0;
    CHAR *P = Line;

    while (*P && FieldCount < 4) {
        Fields[FieldCount++] = P;
        while (*P && *P != ':') P++;
        if (*P == ':') *P++ = '\0';
    }
    if (FieldCount < 3) return;

    gid_t Gid = ParseId(Fields[2]);

    for (UINT32 I = 0; I < GGroupCount; I++) {
        if (GGroups[I].Gid == Gid) return;
    }

    AddGroup(Gid, Fields[0]);

    if (FieldCount >= 4 && Fields[3] && Fields[3][0]) {
        Group *G = &GGroups[GGroupCount - 1];
        CHAR *Save = NULLPTR;
        CHAR *Tok = StrTokR(Fields[3], ",", &Save);
        while (Tok && G->MemberCount < USER_MAX_MEMBERS) {
            for (UINT32 I = 0; I < GUserCount; I++) {
                if (StrCmp(GUsers[I].Name, Tok) == 0) {
                    G->Members[G->MemberCount++] = GUsers[I].Uid;
                    break;
                }
            }
            Tok = StrTokR(NULLPTR, ",", &Save);
        }
    }
}

/* Shadow format: name:$sha256$<salt>$<hash> */
STATIC VOID ParseShadowLine(CHAR *Line) {
    CHAR *P = Line;
    CHAR *Name = P;
    while (*P && *P != ':') P++;
    if (*P != ':') return;
    *P++ = '\0';

    if (GShadowCount >= USER_MAX_USERS) return;

    ShadowEntry *E = &GShadow[GShadowCount++];
    StrnCpy(E->Name, Name, USER_NAME_MAX - 1);

    if (StrnCmp(P, "$sha256$", 8) != 0) {
        E->Valid = FALSE;
        return;
    }
    P += 8;

    CHAR *SaltStart = P;
    while (*P && *P != '$') P++;
    if (*P != '$') {
        E->Valid = FALSE;
        return;
    }
    *P++ = '\0';
    StrnCpy(E->Salt, SaltStart, USER_SALT_MAX - 1);

    StrnCpy(E->Hash, P, USER_HASH_MAX - 1);
    E->Valid = TRUE;
}

/* ============================================================================
 * File loader
 * ============================================================================ */

STATIC INT LoadFile(VfsInode *Base, CONST CHAR *Path, VOID (*LineCallback)(CHAR *)) {
    if (!Base) return NO_OBJECT;
    VfsFile *F = NULLPTR;
    INT Rc = VfsOpen(Base, Path, VFS_O_READ, &F);
    if (Rc != SUCCESS) {
        StdWarnPrintf("user: cannot open %s (%d)\n", Path, Rc);
        return Rc;
    }

    CHAR Buf[4096];
    UINT32 Got = 0;
    Rc = VfsRead(F, Buf, sizeof(Buf) - 1, &Got);
    VfsClose(F);

    if (Rc != SUCCESS) {
        StdWarnPrintf("user: read error on %s (%d)\n", Path, Rc);
        return Rc;
    }
    Buf[Got] = '\0';

    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Buf, "\n", &Save);
    while (Line) {
        USIZE L = StrLen(Line);
        while (L > 0 && (Line[L-1] == '\r' || Line[L-1] == ' ' || Line[L-1] == '\t'))
            Line[--L] = '\0';

        if (L > 0 && Line[0] != '#' && Line[0] != ';')
            LineCallback(Line);

        Line = StrTokR(NULLPTR, "\n", &Save);
    }
    return SUCCESS;
}

STATIC VfsInode *UserFindRootBase(VOID) {
    if (!VfsRootInode) return NULLPTR;

    if (VfsCurrentDir && VfsCurrentDir != VfsRootInode) {
        return VfsCurrentDir;
    }

    /* Namespace root. Use the volume from VfsCurrentDrive if set,
     * otherwise fall back to the first mount. */
    if (VfsCurrentDrive[0]) {
        CHAR Probe[DRIVE_NAME_MAX + 4];
        SnPrintf(Probe, sizeof(Probe), "%s::/", VfsCurrentDrive);
        VfsInode *Base = NULLPTR;
        if (VfsWalk(VfsRootInode, Probe, &Base) == SUCCESS) {
            return Base;
        }
    }

    CHAR DriveName[DRIVE_NAME_MAX];
    if (VfsGetFirstDriveName(DriveName, sizeof(DriveName)) == SUCCESS) {
        CHAR Probe[DRIVE_NAME_MAX + 4];
        SnPrintf(Probe, sizeof(Probe), "%s::/", DriveName);
        VfsInode *Base = NULLPTR;
        if (VfsWalk(VfsRootInode, Probe, &Base) == SUCCESS) {
            return Base;
        }
    }
    return NULLPTR;
}

INT UserLoadFromRoot(VOID) {
    VfsInode *Base = UserFindRootBase();
    if (!Base) return NO_OBJECT;

    UINTPTR F = SpinLockAcquireIrq(&GUserLock);

    /*
     * Clear everything before re-parsing. Without this, every
     * UserLoadFromRoot() call (from UserPasswd, UserAdd, UserDel,
     * and boot) appends duplicate shadow entries. UserCheckPassword
     * keeps the last valid match, but UserGetGroups / user listing
     * would still see stale duplicates.
     */
    GShadowCount = 0;
    MemSet(GShadow, 0, sizeof(GShadow));

    RebuildBuiltins();

    LoadFile(Base, PASSWD_FILE, ParsePasswdLine);
    LoadFile(Base, GROUP_FILE,  ParseGroupLine);
    LoadFile(Base, SHADOW_FILE, ParseShadowLine);

    SpinLockReleaseIrq(&GUserLock, F);

    StdOutPrintf("user: %u user(s), %u group(s), %u shadow entry(ies)\n",
                  GUserCount, GGroupCount, GShadowCount);
    RETURN(SUCCESS);
}

/* ============================================================================
 * Lookup
 * ============================================================================ */

CONST User *UserFindByName(CONST CHAR *Name) {
    if (!Name) return NULLPTR;
    for (UINT32 I = 0; I < GUserCount; I++)
        if (StrCmp(GUsers[I].Name, Name) == 0) return &GUsers[I];
    return NULLPTR;
}

CONST User *UserFindByUid(uid_t Uid) {
    for (UINT32 I = 0; I < GUserCount; I++)
        if (GUsers[I].Uid == Uid) return &GUsers[I];
    return NULLPTR;
}

CONST Group *GroupFindByName(CONST CHAR *Name) {
    if (!Name) return NULLPTR;
    for (UINT32 I = 0; I < GGroupCount; I++)
        if (StrCmp(GGroups[I].Name, Name) == 0) return &GGroups[I];
    return NULLPTR;
}

CONST Group *GroupFindByGid(gid_t Gid) {
    for (UINT32 I = 0; I < GGroupCount; I++)
        if (GGroups[I].Gid == Gid) return &GGroups[I];
    return NULLPTR;
}

/* ============================================================================
 * Password check
 * ============================================================================ */

STATIC VOLATILE UINT32 GFailCount    = 0;
STATIC VOLATILE UINT64 GLockoutUntilMs = 0;

#define USER_MAX_FAILS       5
#define USER_LOCKOUT_MS      30000

INT UserCheckPassword(CONST CHAR *Name, CONST CHAR *Password) {
    if (!Name || !Password) return INCORRECT_VALUE;

    UINT32 Tpm = TimerTicksPerMs();
    UINT64 NowMs = Tpm ? TimerTicks() / Tpm : 0;

    /* ---- Lockout check (no lock needed: read-only fast path) ---- */
    if (NowMs < __atomic_load_n(&GLockoutUntilMs, __ATOMIC_RELAXED)) {
        return BUSY;
    }

    /* ---- Snapshot salt+hash under the lock; do not hash here ---- */
    CHAR  Salt[USER_SALT_MAX];
    CHAR  Hash[USER_HASH_MAX];
    BOOL  HaveEntry = FALSE;

    UINTPTR F = SpinLockAcquireIrq(&GUserLock);

    for (UINT32 I = 0; I < GShadowCount; I++) {
        if (StrCmp(GShadow[I].Name, Name) == 0 && GShadow[I].Valid) {
            StrnCpy(Salt, GShadow[I].Salt, USER_SALT_MAX - 1);
            Salt[USER_SALT_MAX - 1] = '\0';
            StrnCpy(Hash, GShadow[I].Hash, USER_HASH_MAX - 1);
            Hash[USER_HASH_MAX - 1] = '\0';
            HaveEntry = TRUE;
            break;
        }
    }

    SpinLockReleaseIrq(&GUserLock, F);

    USIZE PassLen = StrLen(Password);

    if (!HaveEntry) {
        CHAR Buf[USER_SALT_MAX + 256];
        MemCpy(Buf, "dummy_salt", 10);
        MemCpy(Buf + 10, Password, PassLen);
        UINT8 Digest[SHA256_HASH_SIZE];
        Sha256Hash((CONST UINT8 *)Buf, 10 + PassLen, Digest);
        SecureMemZero(Buf, sizeof(Buf));
        if (__sync_add_and_fetch(&GFailCount, 1) >= USER_MAX_FAILS) {
            __atomic_store_n(&GLockoutUntilMs,
                             NowMs + USER_LOCKOUT_MS,
                             __ATOMIC_RELAXED);
            GFailCount = 0;
        }
        return NOT_FOUND;
    }

    /* ---- Hash outside the lock ---- */
    CHAR Buf[USER_SALT_MAX + 256];
    USIZE SaltLen = StrLen(Salt);
    if (SaltLen + PassLen >= sizeof(Buf)) {
        SecureMemZero(Salt, sizeof(Salt));
        return INCORRECT_VALUE;
    }

    MemCpy(Buf, Salt, SaltLen);
    MemCpy(Buf + SaltLen, Password, PassLen);

    UINT8 Digest[SHA256_HASH_SIZE];
    Sha256Hash((CONST UINT8 *)Buf, (UINT32)(SaltLen + PassLen), Digest);

    CHAR Hex[SHA256_HASH_SIZE * 2 + 1];
    HexEncode(Digest, SHA256_HASH_SIZE, Hex);

    BOOL Match = (StrCaseCmp(Hex, Hash) == 0);

    SecureMemZero(Buf,  sizeof(Buf));
    SecureMemZero(Salt, sizeof(Salt));
    SecureMemZero(Hash, sizeof(Hash));

    /* ---- Update failure counter ---- */
    if (!Match) {
        UINT32 Fails = __sync_add_and_fetch(&GFailCount, 1);
        if (Fails >= USER_MAX_FAILS) {
            __atomic_store_n(&GLockoutUntilMs,
                             NowMs + USER_LOCKOUT_MS,
                             __ATOMIC_RELAXED);
            GFailCount = 0;
        }
    } else {
        GFailCount = 0;
    }

    return Match ? SUCCESS : PERMISSION_DENIED;
}

/* ============================================================================
 * Group membership
 * ============================================================================ */

UINT32 UserGetGroups(uid_t Uid, gid_t *OutGroups, UINT32 Max) {
    if (!OutGroups || Max == 0) return 0;

    UINT32 N = 0;

    CONST User *U = UserFindByUid(Uid);
    if (U && N < Max) OutGroups[N++] = U->Gid;

    for (UINT32 I = 0; I < GGroupCount && N < Max; I++) {
        Group *G = &GGroups[I];
        for (UINT32 K = 0; K < G->MemberCount; K++) {
            if (G->Members[K] == Uid) {
                BOOL Dup = FALSE;
                for (UINT32 J = 0; J < N; J++) {
                    if (OutGroups[J] == G->Gid) { Dup = TRUE; break; }
                }
                if (!Dup) OutGroups[N++] = G->Gid;
                break;
            }
        }
    }
    return N;
}

/* ============================================================================
 * Current session user
 * ============================================================================ */

VOID UserSetCurrent(uid_t Uid, gid_t Gid) {
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);
    __atomic_store_n(&GCurrentUid, Uid, __ATOMIC_RELAXED);
    __atomic_store_n(&GCurrentGid, Gid, __ATOMIC_RELAXED);
    SpinLockReleaseIrq(&GUserLock, F);

    StdOutPrintf("user: session switched to uid=%u gid=%u\n", Uid, Gid);
}

uid_t UserGetCurrentUid(VOID) {
    return __atomic_load_n(&GCurrentUid, __ATOMIC_RELAXED);
}

gid_t UserGetCurrentGid(VOID) {
    return __atomic_load_n(&GCurrentGid, __ATOMIC_RELAXED);
}

CONST User *UserGetCurrent(VOID) {
    return UserFindByUid(UserGetCurrentUid());
}

CONST CHAR *UserGetCurrentName(VOID) {
    STATIC CHAR NameBuf[USER_NAME_MAX];
    uid_t Uid = UserGetCurrentUid();

    UINTPTR F = SpinLockAcquireIrq(&GUserLock);
    CONST User *U = NULLPTR;
    for (UINT32 I = 0; I < GUserCount; I++) {
        if (GUsers[I].Uid == Uid) { U = &GUsers[I]; break; }
    }
    StrnCpy(NameBuf, U ? U->Name : "", USER_NAME_MAX - 1);
    SpinLockReleaseIrq(&GUserLock, F);
    return NameBuf;
}

/* ============================================================================
 * Sudoers — parser
 * ============================================================================ */

STATIC BOOL SudoersResolveUser(CONST CHAR *Name, uid_t *OutUid, BOOL *OutAll) {
    if (StrCaseCmp(Name, "ALL") == 0) {
        *OutAll = TRUE;
        *OutUid = 0;
        return TRUE;
    }
    CONST User *U = UserFindByName(Name);
    if (!U) return FALSE;
    *OutAll = FALSE;
    *OutUid = U->Uid;
    return TRUE;
}

/*
 * Parse one line. Supported form:
 *
 *     <user> ALL = (root|ALL) [NOPASSWD:] <cmd>[, <cmd>...]
 *     <user> ALL = (root|ALL) [NOPASSWD:] ALL
 *
 * Unsupported lines are skipped (with a warning for clearly malformed
 * ones). Group rules (`%wheel ...`) are intentionally not supported
 * yet; add them later if you need them.
 */
STATIC INT SudoersParseLine(CHAR *Line, UINT32 LineNo) {
    while (*Line == ' ' || *Line == '\t') Line++;

    USIZE L = StrLen(Line);
    while (L > 0 && (Line[L-1] == ' ' || Line[L-1] == '\t' ||
                     Line[L-1] == '\r' || Line[L-1] == '\n'))
        Line[--L] = '\0';

    if (L == 0) return NOT_FOUND;
    if (Line[0] == '#') return NOT_FOUND;

    if (GSudoersRuleCount >= SUDOERS_MAX_RULES) {
        StdWarnPrintf("sudoers: too many rules at line %u\n", LineNo);
        return INCORRECT_VALUE;
    }

    /* user */
    CHAR *P = Line;
    CHAR *UserStart = P;
    while (*P && *P != ' ' && *P != '\t') P++;
    if (!*P) return INCORRECT_VALUE;
    *P++ = '\0';

    /* host */
    while (*P == ' ' || *P == '\t') P++;
    CHAR *HostStart = P;
    while (*P && *P != ' ' && *P != '\t') P++;
    if (!*P) return INCORRECT_VALUE;
    *P++ = '\0';

    if (StrCaseCmp(HostStart, "ALL") != 0) {
        StdWarnPrintf("sudoers: only 'ALL' host is supported (line %u)\n",
                       LineNo);
        return NOT_FOUND;
    }

    /* '=' */
    while (*P == ' ' || *P == '\t') P++;
    if (*P != '=') return INCORRECT_VALUE;
    P++;

    /* optional "(runas)" */
    while (*P == ' ' || *P == '\t') P++;
    CHAR *RunAs = (CHAR *)"root";
    if (*P == '(') {
        P++;
        CHAR *RStart = P;
        while (*P && *P != ')') P++;
        if (*P != ')') return INCORRECT_VALUE;
        *P++ = '\0';
        RunAs = RStart;
    }

    /* optional "NOPASSWD:" */
    while (*P == ' ' || *P == '\t') P++;
    BOOL NoPasswd = FALSE;
    if (StrnCmp(P, "NOPASSWD:", 9) == 0) {
        NoPasswd = TRUE;
        P += 9;
    } else if (StrnCmp(P, "PASSWD:", 7) == 0) {
        P += 7;
    }

    while (*P == ' ' || *P == '\t') P++;
    if (!*P) return INCORRECT_VALUE;

    /* resolve user */
    BOOL AllUsers = FALSE;
    uid_t Uid = 0;
    if (!SudoersResolveUser(UserStart, &Uid, &AllUsers)) {
        StdWarnPrintf("sudoers: unknown user '%s' at line %u\n",
                       UserStart, LineNo);
        return NOT_FOUND;
    }

    /* resolve runas */
    BOOL RunAsRoot = FALSE;
    if (StrCaseCmp(RunAs, "root") == 0 || StrCaseCmp(RunAs, "ALL") == 0) {
        RunAsRoot = TRUE;
    } else {
        StdWarnPrintf("sudoers: only (root) or (ALL) supported (line %u)\n",
                       LineNo);
        return NOT_FOUND;
    }

    SudoersRule *R = &GSudoersRules[GSudoersRuleCount];
    MemSet(R, 0, sizeof(*R));
    R->Used      = TRUE;
    R->AllUsers  = AllUsers;
    R->Uid       = Uid;
    R->RunAsRoot = RunAsRoot;
    R->NoPasswd  = NoPasswd;

    /* command list */
    if (StrCaseCmp(P, "ALL") == 0) {
        R->AllCmds = TRUE;
        GSudoersRuleCount++;
        return SUCCESS;
    }

    CHAR *CmdSave = NULLPTR;
    CHAR *Cmd = StrTokR(P, ",", &CmdSave);
    while (Cmd) {
        while (*Cmd == ' ' || *Cmd == '\t') Cmd++;
        USIZE CL = StrLen(Cmd);
        while (CL > 0 && (Cmd[CL-1] == ' ' || Cmd[CL-1] == '\t'))
            Cmd[--CL] = '\0';
        if (CL > 0 && R->CmdCount < SUDOERS_MAX_CMDS) {
            StrnCpy(R->Cmds[R->CmdCount].Path, Cmd, SUDOERS_PATH_LEN - 1);
            R->CmdCount++;
        }
        Cmd = StrTokR(NULLPTR, ",", &CmdSave);
    }

    if (R->CmdCount == 0) {
        R->Used = FALSE;
        return NOT_FOUND;
    }

    GSudoersRuleCount++;
    return SUCCESS;
}

INT SudoersLoad(VOID) {
    GSudoersRuleCount = 0;
    MemSet(GSudoersRules, 0, sizeof(GSudoersRules));

    VfsInode *Base = UserFindRootBase();
    if (!Base) return NO_OBJECT;

    VfsFile *F = NULLPTR;
    INT Rc = VfsOpen(Base, SUDOERS_FILE, VFS_O_READ, &F);
    if (Rc != SUCCESS) {
        StdWarnPrintf("sudoers: cannot open %s (%d)\n", SUDOERS_FILE, Rc);
        return Rc;
    }

    CHAR Buf[4096];
    UINT32 Got = 0;
    Rc = VfsRead(F, Buf, sizeof(Buf) - 1, &Got);
    VfsClose(F);
    if (Rc != SUCCESS) return Rc;
    Buf[Got] = '\0';

    UINT32 LineNo = 0;
    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Buf, "\n", &Save);
    while (Line) {
        LineNo++;
        SudoersParseLine(Line, LineNo);
        Line = StrTokR(NULLPTR, "\n", &Save);
    }

    StdOutPrintf("sudoers: %u rule(s) loaded from %s\n",
                  GSudoersRuleCount, SUDOERS_FILE);
    return SUCCESS;
}

/* ============================================================================
 * Sudoers — matching
 * ============================================================================ */

STATIC BOOL SudoersCmdMatches(CONST CHAR *RulePath, CONST CHAR *CmdPath) {
    if (StrCaseCmp(RulePath, "ALL") == 0) return TRUE;
    return StrCmp(RulePath, CmdPath) == 0;
}

SudoersResult SudoersCheck(uid_t Uid, CONST CHAR *CmdPath) {
    if (!CmdPath || !CmdPath[0]) return SUDOERS_DENY;
    if (Uid == 0) return SUDOERS_ALLOW_NOPASSWD;   /* root always */

    for (UINT32 I = 0; I < GSudoersRuleCount; I++) {
        SudoersRule *R = &GSudoersRules[I];
        if (!R->Used) continue;
        if (!R->AllUsers && R->Uid != Uid) continue;

        if (R->AllCmds) {
            return R->NoPasswd ? SUDOERS_ALLOW_NOPASSWD : SUDOERS_ALLOW;
        }
        for (UINT32 K = 0; K < R->CmdCount; K++) {
            if (SudoersCmdMatches(R->Cmds[K].Path, CmdPath)) {
                return R->NoPasswd ? SUDOERS_ALLOW_NOPASSWD : SUDOERS_ALLOW;
            }
        }
    }
    return SUDOERS_DENY;
}

SudoersResult SudoersCheckByName(uid_t Uid, CONST CHAR *CmdName) {
    if (!CmdName || !CmdName[0]) return SUDOERS_DENY;

    /* Absolute path: check as-is. */
    if (CmdName[0] == '/') {
        return SudoersCheck(Uid, CmdName);
    }

    /* Try /bin/<name> then /usr/bin/<name>. */
    CHAR Path[SUDOERS_PATH_LEN];
    SnPrintf(Path, sizeof(Path), "/bin/%s", CmdName);
    SudoersResult R = SudoersCheck(Uid, Path);
    if (R != SUDOERS_DENY) return R;

    SnPrintf(Path, sizeof(Path), "/usr/bin/%s", CmdName);
    return SudoersCheck(Uid, Path);
}

VOID SudoersDump(VOID) {
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);

    StdOutPrintf("Sudoers rules (%u):\n", GSudoersRuleCount);
    for (UINT32 I = 0; I < GSudoersRuleCount; I++) {
        SudoersRule *R = &GSudoersRules[I];
        if (!R->Used) continue;
        StdOutPrintf("  [%u] user=%s uid=%u runas=root nopasswd=%u allcmds=%u cmds=%u\n",
                      I,
                      R->AllUsers ? "ALL" : "(uid)",
                      R->Uid,
                      R->NoPasswd ? 1 : 0,
                      R->AllCmds ? 1 : 0,
                      R->CmdCount);
        for (UINT32 K = 0; K < R->CmdCount; K++) {
            StdOutPrintf("        cmd: %s\n", R->Cmds[K].Path);
        }
    }

    SpinLockReleaseIrq(&GUserLock, F);
}

/* ============================================================================
 * Diagnostics
 * ============================================================================ */

VOID UserDump(VOID) {
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);

    StdOutPrintf("Users (%u):\n", GUserCount);
    for (UINT32 I = 0; I < GUserCount; I++) {
        User *U = &GUsers[I];
        StdOutPrintf("  %-16s uid=%u gid=%u home=%s shell=%s\n",
                      U->Name, U->Uid, U->Gid, U->Home, U->Shell);
    }

    StdOutPrintf("Groups (%u):\n", GGroupCount);
    for (UINT32 I = 0; I < GGroupCount; I++) {
        Group *G = &GGroups[I];
        StdOutPrintf("  %-16s gid=%u members=%u\n",
                      G->Name, G->Gid, G->MemberCount);
    }

    SpinLockReleaseIrq(&GUserLock, F);

    /* Sudoers dump uses its own lock scope; call it outside GUserLock. */
    SudoersDump();
}

INT UserSnapshotByName(CONST CHAR *Name, User *Out) {
    if (!Name || !Out) return INCORRECT_VALUE;
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);
    CONST User *U = NULLPTR;
    for (UINT32 I = 0; I < GUserCount; I++) {
        if (StrCmp(GUsers[I].Name, Name) == 0) { U = &GUsers[I]; break; }
    }
    if (!U) { SpinLockReleaseIrq(&GUserLock, F); return NOT_FOUND; }
    *Out = *U;
    SpinLockReleaseIrq(&GUserLock, F);
    return SUCCESS;
}

INT UserSnapshotByUid(uid_t Uid, User *Out) {
    if (!Out) return INCORRECT_VALUE;
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);
    CONST User *U = NULLPTR;
    for (UINT32 I = 0; I < GUserCount; I++) {
        if (GUsers[I].Uid == Uid) { U = &GUsers[I]; break; }
    }
    if (!U) { SpinLockReleaseIrq(&GUserLock, F); return NOT_FOUND; }
    *Out = *U;
    SpinLockReleaseIrq(&GUserLock, F);
    return SUCCESS;
}

UINT32 UserGroupCount(uid_t Uid) {
    gid_t Tmp[USER_MAX_GROUPS_PER_TASK];
    return UserGetGroups(Uid, Tmp, USER_MAX_GROUPS_PER_TASK);
}

BOOL UserAnyPasswordSet(VOID) {
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);
    BOOL Any = (GShadowCount > 0);
    SpinLockReleaseIrq(&GUserLock, F);
    return Any;
}

BOOL UserHasPassword(CONST CHAR *Name) {
    if (!Name) return FALSE;
    UINTPTR F = SpinLockAcquireIrq(&GUserLock);
    BOOL Has = FALSE;
    for (UINT32 I = 0; I < GShadowCount; I++) {
        if (StrCmp(GShadow[I].Name, Name) == 0 && GShadow[I].Valid) {
            Has = TRUE;
            break;
        }
    }
    SpinLockReleaseIrq(&GUserLock, F);
    return Has;
}