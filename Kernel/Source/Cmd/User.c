#include <Mem/Allocator.h>
#include <Crypto/Sha256.h>
#include <Lib/Console.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Lib/StdIo.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Scheduler.h>
#include <Cmd/User.h>
#include <Return.h>
#include <Fs/Vfs.h>
#include <Cred.h>
#include <User.h>

/* ============================================================================
 * Helpers
 * ============================================================================ */

STATIC VOID HexEncode(const UINT8 *Data, USIZE Len, CHAR *Out) {
    STATIC const CHAR Hex[] = "0123456789abcdef";
    for (USIZE I = 0; I < Len; I++) {
        Out[I*2]   = Hex[Data[I] >> 4];
        Out[I*2+1] = Hex[Data[I] & 0xF];
    }
    Out[Len*2] = '\0';
}

/* Generate a fresh salt from the RNG and write it as hex. */
STATIC VOID GenerateSaltHex(CHAR *Out, USIZE HexLen) {
    if (HexLen < 17) return;
    UINT8 Raw[8];
    extern INT RngGetRandomBytes(UINT8 *, UINT32);
    if (RngGetRandomBytes(Raw, sizeof(Raw)) != 0) {
        /* Fall back to TSC if RNG is unavailable. */
        extern UINT64 TimerTicks(VOID);
        UINT64 T = TimerTicks();
        MemCpy(Raw, &T, sizeof(Raw));
    }
    HexEncode(Raw, sizeof(Raw), Out);
}

/* Compute SHA-256(salt || password) as lowercase hex. */
STATIC VOID ComputePasswordHash(const CHAR *Salt, const CHAR *Password,
                                CHAR *OutHex) {
    CHAR Buf[USER_SALT_MAX + 256];
    USIZE SL = StrLen(Salt);
    USIZE PL = StrLen(Password);
    if (SL + PL >= sizeof(Buf)) {
        if (OutHex) OutHex[0] = '\0';
        return;
    }
    MemCpy(Buf, Salt, SL);
    MemCpy(Buf + SL, Password, PL);

    UINT8 Digest[SHA256_HASH_SIZE];
    Sha256Hash((const UINT8 *)Buf, (UINT32)(SL + PL), Digest);
    HexEncode(Digest, SHA256_HASH_SIZE, OutHex);

    volatile UINT8 *V = (volatile UINT8 *)Buf;
    for (USIZE I = 0; I < SL + PL; I++) V[I] = 0;
}

/* ============================================================================
 * Filesystem helpers for setuproot / user add / user del
 * ============================================================================ */

STATIC VfsInode *EnsureDir(VfsInode *Parent, const CHAR *Name) {
    VfsInode *Existing = NULLPTR;
    if (VfsWalk(Parent, Name, &Existing) == SUCCESS) {
        if (Existing->IMode == FT_DIR) return Existing;
        VfsInodeUnref(Existing);
        return NULLPTR;
    }
    VfsInode *New = NULLPTR;
    if (VfsMkdir(Parent, Name, FT_DIR, &New) == SUCCESS) return New;
    return NULLPTR;
}

STATIC VfsInode *EnsureEtc(VOID) {
    VfsInode *Base = VfsCurrentDir ? VfsCurrentDir : VfsRootInode;
    return EnsureDir(Base, "etc");
}

STATIC VfsInode *EnsureHome(VOID) {
    VfsInode *Base = VfsCurrentDir ? VfsCurrentDir : VfsRootInode;
    return EnsureDir(Base, "home");
}

STATIC INT WriteFileRaw(VfsInode *Dir, const CHAR *Name,
                        const CHAR *Content, UINT32 Len,
                        UINT32 Uid, UINT32 Gid, UINT32 Mode) {
    VfsFile *F = NULLPTR;
    INT Rc = VfsOpen(Dir, Name,
                     VFS_O_WRITE | VFS_O_CREAT | VFS_O_TRUNC, &F);
    if (Rc != SUCCESS) return Rc;

    UINT32 Written = 0;
    Rc = VfsWrite(F, Content, Len, &Written);
    VfsClose(F);

    if (Rc != SUCCESS || Written != Len) return IO_ERROR;

    /* Set owner / mode on the inode if the FS supports it. */
    VfsInode *I = NULLPTR;
    if (VfsWalk(Dir, Name, &I) == SUCCESS) {
        I->IUid = Uid;
        I->IGid = Gid;
        I->IMode = (I->IMode & 0xF000u) | (Mode & 0x0FFFu);
        VfsInodeUnref(I);
    }
    return SUCCESS;
}

/* ============================================================================
 * /etc/sudoers helpers
 *
 * The sudoers file is a plain text file. We only ever modify whole lines
 * (append a grant, or remove lines whose first field is a given user).
 * Everything else is preserved byte-for-byte.
 * ============================================================================ */

#define SUDOERS_BUF_MAX 8192

/* Read /etc/sudoers into Buf. Returns SUCCESS even if the file is missing
 * (Buf becomes empty). */
STATIC INT ReadSudoers(VfsInode *EtcDir, CHAR *Buf, USIZE BufSize,
                        UINT32 *OutLen) {
    if (!EtcDir || !Buf || BufSize < 2 || !OutLen) RETURN(INCORRECT_VALUE);
    Buf[0] = '\0';
    *OutLen = 0;

    VfsFile *F = NULLPTR;
    if (VfsOpen(EtcDir, "sudoers", VFS_O_READ, &F) != SUCCESS) {
        return SUCCESS;   /* missing file is fine */
    }
    UINT32 Got = 0;
    VfsRead(F, Buf, (UINT32)(BufSize - 1), &Got);
    VfsClose(F);
    Buf[Got] = '\0';
    *OutLen = Got;
    RETURN(SUCCESS);
}

/* Append one line to /etc/sudoers. If the exact same line already exists,
 * do nothing. If the file already has a grant for this user, do nothing
 * (the caller is responsible for not duplicating). */
STATIC INT AppendSudoersLine(VfsInode *EtcDir, const CHAR *Line) {
    if (!EtcDir || !Line || !Line[0]) RETURN(INCORRECT_VALUE);

    CHAR Buf[SUDOERS_BUF_MAX];
    UINT32 Len = 0;
    INT Rc = ReadSudoers(EtcDir, Buf, sizeof(Buf), &Len);
    if (Rc != SUCCESS) RETURN(Rc);

    /* Fast path: identical line already present. */
    if (StrStr(Buf, Line) != NULLPTR) RETURN(SUCCESS);

    USIZE LineLen = StrLen(Line);
    if (Len + LineLen + 2 >= sizeof(Buf)) RETURN(NO_MEMORY);

    /* Ensure file ends with a newline before appending. */
    if (Len > 0 && Buf[Len - 1] != '\n') {
        Buf[Len++] = '\n';
    }
    MemCpy(Buf + Len, Line, LineLen);
    Len += LineLen;
    Buf[Len++] = '\n';
    Buf[Len] = '\0';

    return WriteFileRaw(EtcDir, "sudoers", Buf, Len, 0, 0, 0440);
}

/* Remove every non-comment line whose first field (up to space/tab)
 * equals UserName. Returns SUCCESS even if the file did not exist. */
STATIC INT RemoveSudoersUser(VfsInode *EtcDir, const CHAR *UserName) {
    if (!EtcDir || !UserName || !UserName[0]) RETURN(INCORRECT_VALUE);

    CHAR Buf[SUDOERS_BUF_MAX];
    UINT32 Len = 0;
    INT Rc = ReadSudoers(EtcDir, Buf, sizeof(Buf), &Len);
    if (Rc != SUCCESS) RETURN(Rc);
    if (Len == 0) RETURN(SUCCESS);

    CHAR Out[SUDOERS_BUF_MAX];
    USIZE OutLen = 0;
    USIZE UNameLen = StrLen(UserName);

    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Buf, "\n", &Save);
    while (Line) {
        /* Skip leading whitespace. */
        CHAR *P = Line;
        while (*P == ' ' || *P == '\t') P++;

        BOOL Drop = FALSE;
        if (*P == '\0' || *P == '#') {
            Drop = FALSE;   /* keep blanks and comments */
        } else {
            USIZE FLen = 0;
            while (P[FLen] && P[FLen] != ' ' && P[FLen] != '\t') FLen++;
            if (FLen == UNameLen && StrnCmp(P, UserName, UNameLen) == 0) {
                Drop = TRUE;
            }
        }

        if (!Drop) {
            USIZE L = StrLen(Line);
            if (OutLen + L + 1 < sizeof(Out)) {
                MemCpy(Out + OutLen, Line, L);
                OutLen += L;
                Out[OutLen++] = '\n';
            }
        }
        Line = StrTokR(NULLPTR, "\n", &Save);
    }
    Out[OutLen] = '\0';

    return WriteFileRaw(EtcDir, "sudoers", Out, (UINT32)OutLen, 0, 0, 0440);
}

/* True if the sudoers file already contains a grant whose first field
 * equals UserName (non-comment). */
STATIC BOOL SudoersHasGrantForUser(VfsInode *EtcDir, const CHAR *UserName) {
    if (!EtcDir || !UserName || !UserName[0]) return FALSE;

    CHAR Buf[SUDOERS_BUF_MAX];
    UINT32 Len = 0;
    if (ReadSudoers(EtcDir, Buf, sizeof(Buf), &Len) != SUCCESS) return FALSE;
    if (Len == 0) return FALSE;

    USIZE UNameLen = StrLen(UserName);
    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Buf, "\n", &Save);
    while (Line) {
        CHAR *P = Line;
        while (*P == ' ' || *P == '\t') P++;
        if (*P != '\0' && *P != '#') {
            USIZE FLen = 0;
            while (P[FLen] && P[FLen] != ' ' && P[FLen] != '\t') FLen++;
            if (FLen == UNameLen && StrnCmp(P, UserName, UNameLen) == 0) {
                return TRUE;
            }
        }
        Line = StrTokR(NULLPTR, "\n", &Save);
    }
    return FALSE;
}

/* ============================================================================
 * setuproot
 * ============================================================================ */

STATIC INT UserSetupRoot(INT ArgC, const CHAR *ArgV[]) {
    (VOID)ArgC; (VOID)ArgV;

    Task *Cur = GetCurrentTask();
    if (!Cur) return -1;

    if (!VfsRootInode) {
        StdErrPrintf("user setuproot: VFS not ready\n");
        return -1;
    }

    /* Check whether /etc/passwd already exists. */
    BOOL PasswdExists = FALSE;
    VfsInode *EtcProbe = NULLPTR;
    if (VfsWalk(VfsRootInode, "/etc/passwd", &EtcProbe) == SUCCESS) {
        PasswdExists = TRUE;
        VfsInodeUnref(EtcProbe);
    }

    if (PasswdExists) {
        if (Cur->Euid != 0) {
            StdErrPrintf("user setuproot: /etc/passwd already exists; "
                         "only root may overwrite it\n");
            return -1;
        }
        StdOutPrintf("user setuproot: /etc/passwd already exists; "
                     "overwriting as root\n");
    } else {
        /* Bootstrap: allow guest or root. */
        if (Cur->Euid != 0 && Cur->Euid != UID_GUEST) {
            StdErrPrintf("user setuproot: only root or guest may run "
                         "bootstrap\n");
            return -1;
        }
    }

    /* 1. Ensure /etc exists. */
    VfsInode *EtcDir = EnsureEtc();
    if (!EtcDir) {
        StdErrPrintf("user setuproot: cannot create /etc\n");
        return -1;
    }

    /* 2. Ensure /home exists. */
    VfsInode *HomeDir = EnsureHome();
    if (!HomeDir) {
        StdErrPrintf("user setuproot: cannot create /home\n");
        VfsInodeUnref(EtcDir);
        return -1;
    }

    /* 3. Create home directories. */
    VfsInode *RootHome  = EnsureDir(HomeDir, "root");
    VfsInode *GuestHome = EnsureDir(HomeDir, "guest");
    if (!RootHome || !GuestHome) {
        StdErrPrintf("user setuproot: cannot create home directories\n");
        if (RootHome)  VfsInodeUnref(RootHome);
        if (GuestHome) VfsInodeUnref(GuestHome);
        VfsInodeUnref(HomeDir);
        VfsInodeUnref(EtcDir);
        return -1;
    }

    /* 4. Generate a password for root. For bootstrap we ask for one. */
    CHAR RootPass[256];
    RootPass[0] = '\0';
    if (Cur->Euid == 0 || Cur->Euid == UID_GUEST) {
        if (!PromptLine("New root password: ", RootPass, sizeof(RootPass), FALSE) ||
            RootPass[0] == '\0') {
            /* Allow empty password only if the caller is root. */
            if (Cur->Euid != 0) {
                StdErrPrintf("user setuproot: root password required\n");
                volatile UINT8 *V = (volatile UINT8 *)RootPass;
                for (USIZE I = 0; I < sizeof(RootPass); I++) V[I] = 0;
                VfsInodeUnref(RootHome);
                VfsInodeUnref(GuestHome);
                VfsInodeUnref(HomeDir);
                VfsInodeUnref(EtcDir);
                return -1;
            }
        }
    }

    CHAR RootSalt[USER_SALT_MAX];
    GenerateSaltHex(RootSalt, 17);

    CHAR RootHash[USER_HASH_MAX];
    if (RootPass[0]) {
        ComputePasswordHash(RootSalt, RootPass, RootHash);
    } else {
        /* Empty password = literal "!" hash, meaning "no login". */
        StrCpy(RootHash, "!");
        StrCpy(RootSalt, "");
    }

    volatile UINT8 *VP = (volatile UINT8 *)RootPass;
    for (USIZE I = 0; I < sizeof(RootPass); I++) VP[I] = 0;

    /* 5. Build passwd, group, shadow. */
    CHAR Passwd[512];
    CHAR Group[256];
    CHAR Shadow[512];

    SnPrintf(Passwd, sizeof(Passwd),
        "root:x:0:0:root:/root:/bin/sh\n"
        "guest:x:1000:1000:guest:/home/guest:/bin/sh\n"
        "nobody:x:65534:65534:nobody:/:/bin/sh\n");

    SnPrintf(Group, sizeof(Group),
        "root:x:0:\n"
        "guest:x:1000:\n"
        "nogroup:x:65534:\n");

    if (RootPass[0]) {
        SnPrintf(Shadow, sizeof(Shadow),
            "root:$sha256$%s$%s\n"
            "guest:$sha256$!\n",        /* "!" = no login */
            RootSalt, RootHash);
    } else {
        SnPrintf(Shadow, sizeof(Shadow),
            "root:$sha256$!\n"
            "guest:$sha256$!\n");
    }

    STATIC const CHAR SudoersDefault[] =
        "# 2kOS sudoers\n"
        "#\n"
        "# Format: <user> ALL = (root) [NOPASSWD:] <cmd>[, <cmd>...]\n"
        "#   <cmd> is either an absolute path (e.g. /bin/mount) or ALL.\n"
        "#   Built-in shell commands (su, sudo, user, mount, ...) are\n"
        "#   matched by name; external binaries by absolute path.\n"
        "#\n"
        "# Default policy:\n"
        "#   - root bypasses sudoers entirely (handled in code).\n"
        "#   - guest may run any command via sudo, but must prove it\n"
        "#     is guest with guest's password (Linux model).\n"
        "#\n"
        "guest ALL = (root) ALL\n";

    /* 6. Write files. */
    INT Rc;
    Rc = WriteFileRaw(EtcDir, "passwd", Passwd, (UINT32)StrLen(Passwd),
                      0, 0, 0644);
    if (Rc != SUCCESS) {
        StdErrPrintf("user setuproot: cannot write /etc/passwd (%d)\n", Rc);
        goto out;
    }

    Rc = WriteFileRaw(EtcDir, "group", Group, (UINT32)StrLen(Group),
                      0, 0, 0644);
    if (Rc != SUCCESS) {
        StdErrPrintf("user setuproot: cannot write /etc/group (%d)\n", Rc);
        goto out;
    }

    Rc = WriteFileRaw(EtcDir, "shadow", Shadow, (UINT32)StrLen(Shadow),
                      0, 0, 0600);
    if (Rc != SUCCESS) {
        StdErrPrintf("user setuproot: cannot write /etc/shadow (%d)\n", Rc);
        goto out;
    }

    Rc = WriteFileRaw(EtcDir, "sudoers",
                       SudoersDefault, (UINT32)StrLen(SudoersDefault),
                       0, 0, 0440);
    if (Rc != SUCCESS) {
        StdErrPrintf("user setuproot: cannot write /etc/sudoers (%d)\n", Rc);
        goto out;
    }

    StdOutPrintf("user setuproot: created /etc/passwd, /etc/group, "
                 "/etc/shadow, /etc/sudoers\n");
    StdOutPrintf("user setuproot: created /home/root, /home/guest\n");

    /* 7. Reload the user database so the changes take effect immediately. */
    UserLoadFromRoot();
    SudoersLoad();

out:
    VfsInodeUnref(RootHome);
    VfsInodeUnref(GuestHome);
    VfsInodeUnref(HomeDir);
    VfsInodeUnref(EtcDir);
    return (Rc == SUCCESS) ? 0 : -1;
}

/* ============================================================================
 * add / del / passwd
 * ============================================================================ */

STATIC INT UserAdd(INT ArgC, const CHAR *ArgV[]) {
    Task *Cur = GetCurrentTask();
    if (!Cur || Cur->Euid != 0) {
        StdErrPrintf("user add: permission denied (root only)\n");
        return -1;
    }
    if (ArgC < 5) {
        StdErrPrintf("usage: user add <name> <uid> <gid> [home] [shell]\n");
        return -1;
    }

    const CHAR *Name = ArgV[2];
    UINT32 Uid = (UINT32)AToI(ArgV[3]);
    UINT32 Gid = (UINT32)AToI(ArgV[4]);
    const CHAR *Home  = (ArgC >= 6) ? ArgV[5] : "/";
    const CHAR *Shell = (ArgC >= 7) ? ArgV[6] : "/bin/sh";

    /* Check for duplicates. */
    if (UserFindByName(Name)) {
        StdErrPrintf("user add: user '%s' already exists\n", Name);
        return -1;
    }
    if (UserFindByUid(Uid)) {
        StdErrPrintf("user add: uid %u already taken\n", Uid);
        return -1;
    }

    /* Append to /etc/passwd. */
    VfsInode *EtcDir = NULLPTR;
    if (VfsWalk(VfsRootInode, "/etc", &EtcDir) != SUCCESS) {
        StdErrPrintf("user add: /etc not found. Run 'user setuproot' first.\n");
        return -1;
    }

    VfsFile *F = NULLPTR;
    INT Rc = VfsOpen(EtcDir, "passwd",
                     VFS_O_READ | VFS_O_WRITE | VFS_O_APPEND, &F);
    if (Rc != SUCCESS) {
        VfsInodeUnref(EtcDir);
        StdErrPrintf("user add: cannot open /etc/passwd (%d)\n", Rc);
        return -1;
    }

    CHAR Line[256];
    INT Len = SnPrintf(Line, sizeof(Line), "%s:x:%u:%u:%s:%s:%s\n",
                        Name, Uid, Gid, Name, Home, Shell);
    UINT32 Written = 0;
    Rc = VfsWrite(F, Line, (UINT32)Len, &Written);
    VfsClose(F);
    VfsInodeUnref(EtcDir);

    if (Rc != SUCCESS || Written != (UINT32)Len) {
        StdErrPrintf("user add: write failed\n");
        return -1;
    }

    /*
     * Grant sudo to the new user, matching the default policy that
     * `user setuproot` writes for `guest`. The admin can tighten this
     * by editing /etc/sudoers later.
     *
     * Skip this if the user somehow already has a rule (should not
     * happen, but harmless if it does).
     */
    VfsInode *EtcForSudoers = NULLPTR;
    if (VfsWalk(VfsRootInode, "/etc", &EtcForSudoers) == SUCCESS) {
        if (!SudoersHasGrantForUser(EtcForSudoers, Name)) {
            CHAR Grant[USER_NAME_MAX + 32];
            SnPrintf(Grant, sizeof(Grant), "%s ALL = (root) ALL", Name);
            INT Gr = AppendSudoersLine(EtcForSudoers, Grant);
            if (Gr != SUCCESS) {
                StdWarnPrintf("user add: cannot update /etc/sudoers (%d); "
                              "%s will need manual sudo grant\n",
                              Gr, Name);
            }
        }
        VfsInodeUnref(EtcForSudoers);
    }

    /* Reload both databases. */
    UserLoadFromRoot();
    SudoersLoad();

    StdOutPrintf("user add: created '%s' uid=%u gid=%u\n", Name, Uid, Gid);
    return 0;
}

STATIC INT UserDel(INT ArgC, const CHAR *ArgV[]) {
    Task *Cur = GetCurrentTask();
    if (!Cur || Cur->Euid != 0) {
        StdErrPrintf("user del: permission denied (root only)\n");
        return -1;
    }
    if (ArgC < 3) {
        StdErrPrintf("usage: user del <name>\n");
        return -1;
    }

    const CHAR *Name = ArgV[2];
    if (StrCmp(Name, "root") == 0) {
        StdErrPrintf("user del: refusing to delete root\n");
        return -1;
    }
    if (!UserFindByName(Name)) {
        StdErrPrintf("user del: no such user '%s'\n", Name);
        return -1;
    }

    /* For simplicity, rewrite /etc/passwd without this user. */
    VfsInode *EtcDir = NULLPTR;
    if (VfsWalk(VfsRootInode, "/etc", &EtcDir) != SUCCESS) {
        StdErrPrintf("user del: /etc not found\n");
        return -1;
    }

    VfsFile *F = NULLPTR;
    INT Rc = VfsOpen(EtcDir, "passwd", VFS_O_READ, &F);
    if (Rc != SUCCESS) {
        VfsInodeUnref(EtcDir);
        return -1;
    }
    CHAR Buf[2048];
    UINT32 Got = 0;
    Rc = VfsRead(F, Buf, sizeof(Buf) - 1, &Got);
    VfsClose(F);
    if (Rc != SUCCESS) { VfsInodeUnref(EtcDir); return -1; }
    Buf[Got] = '\0';

    /* Rewrite without the matching line. */
    CHAR Out[2048];
    USIZE OutLen = 0;
    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Buf, "\n", &Save);
    while (Line) {
        /* Match by name up to ':'. */
        const CHAR *Colon = StrChr(Line, ':');
        USIZE NameLen = Colon ? (USIZE)(Colon - Line) : StrLen(Line);
        BOOL Match = (NameLen == StrLen(Name) &&
                      StrnCmp(Line, Name, NameLen) == 0);
        if (!Match) {
            USIZE L = StrLen(Line);
            if (OutLen + L + 1 < sizeof(Out)) {
                MemCpy(Out + OutLen, Line, L);
                OutLen += L;
                Out[OutLen++] = '\n';
            }
        }
        Line = StrTokR(NULLPTR, "\n", &Save);
    }
    Out[OutLen] = '\0';

    VfsFile *W = NULLPTR;
    Rc = VfsOpen(EtcDir, "passwd",
                 VFS_O_WRITE | VFS_O_CREAT | VFS_O_TRUNC, &W);
    if (Rc != SUCCESS) {
        VfsInodeUnref(EtcDir);
        return -1;
    }

    UINT32 Written = 0;
    Rc = VfsWrite(W, Out, (UINT32)OutLen, &Written);
    VfsClose(W);

    /* Remove this user from /etc/sudoers, so that re-creating the name
     * later does not silently re-grant sudo (the new uid may be
     * different, and the admin may not want that). */
    INT Sr = RemoveSudoersUser(EtcDir, Name);
    if (Sr != SUCCESS) {
        StdWarnPrintf("user del: cannot clean /etc/sudoers (%d)\n", Sr);
    }

    VfsInodeUnref(EtcDir);

    UserLoadFromRoot();
    SudoersLoad();

    StdOutPrintf("user del: removed '%s'\n", Name);
    return (Rc == SUCCESS) ? 0 : -1;
}

STATIC INT UserPasswd(INT ArgC, const CHAR *ArgV[]) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return -1;

    const CHAR *Target = (ArgC >= 3) ? ArgV[2] : NULLPTR;

    /* If no target — change own password. */
    if (!Target) {
        const User *Self = UserFindByUid(Cur->Uid);
        if (!Self) {
            StdErrPrintf("user passwd: current uid not in database\n");
            return -1;
        }
        Target = Self->Name;
    }

    const User *U = UserFindByName(Target);
    if (!U) {
        StdErrPrintf("user passwd: no such user '%s'\n", Target);
        return -1;
    }
    if (Cur->Euid != 0 && U->Uid != Cur->Uid) {
        StdErrPrintf("user passwd: permission denied\n");
        return -1;
    }

    CHAR P1[256], P2[256];
    if (!PromptLine("New password: ", P1, sizeof(P1), FALSE)) return -1;
    if (!PromptLine("Repeat: ", P2, sizeof(P2), FALSE)) return -1;

    BOOL Match = (StrCmp(P1, P2) == 0);
    volatile UINT8 *V = (volatile UINT8 *)P2;
    for (USIZE I = 0; I < sizeof(P2); I++) V[I] = 0;

    if (!Match) {
        StdErrPrintf("user passwd: passwords do not match\n");
        V = (volatile UINT8 *)P1;
        for (USIZE I = 0; I < sizeof(P1); I++) V[I] = 0;
        return -1;
    }

    CHAR Salt[USER_SALT_MAX];
    GenerateSaltHex(Salt, 17);

    CHAR Hash[USER_HASH_MAX];
    ComputePasswordHash(Salt, P1, Hash);

    V = (volatile UINT8 *)P1;
    for (USIZE I = 0; I < sizeof(P1); I++) V[I] = 0;

    /* Rewrite /etc/shadow. */
    VfsInode *EtcDir = NULLPTR;
    if (VfsWalk(VfsRootInode, "/etc", &EtcDir) != SUCCESS) return -1;

    VfsFile *F = NULLPTR;
    if (VfsOpen(EtcDir, "shadow", VFS_O_READ, &F) != SUCCESS) {
        VfsInodeUnref(EtcDir);
        return -1;
    }
    CHAR Buf[2048];
    UINT32 Got = 0;
    VfsRead(F, Buf, sizeof(Buf) - 1, &Got);
    VfsClose(F);
    Buf[Got] = '\0';

    CHAR Out[2048];
    USIZE OutLen = 0;
    BOOL Replaced = FALSE;
    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Buf, "\n", &Save);
    while (Line) {
        const CHAR *Colon = StrChr(Line, ':');
        USIZE NameLen = Colon ? (USIZE)(Colon - Line) : StrLen(Line);
        BOOL Match2 = (NameLen == StrLen(Target) &&
                       StrnCmp(Line, Target, NameLen) == 0);
        CHAR NewLine[256];
        const CHAR *Src = Line;
        USIZE L;
        if (Match2) {
            L = (USIZE)SnPrintf(NewLine, sizeof(NewLine),
                                "%s:$sha256$%s$%s", Target, Salt, Hash);
            Src = NewLine;
            Replaced = TRUE;
        } else {
            L = StrLen(Line);
        }
        if (OutLen + L + 1 < sizeof(Out)) {
            MemCpy(Out + OutLen, Src, L);
            OutLen += L;
            Out[OutLen++] = '\n';
        }
        Line = StrTokR(NULLPTR, "\n", &Save);
    }
    if (!Replaced) {
        /* Append. */
        USIZE L = (USIZE)SnPrintf((CHAR *)(Out + OutLen),
                                   sizeof(Out) - OutLen,
                                   "%s:$sha256$%s$%s\n", Target, Salt, Hash);
        OutLen += L;
    }
    Out[OutLen] = '\0';

    VfsFile *W = NULLPTR;
    if (VfsOpen(EtcDir, "shadow",
                VFS_O_WRITE | VFS_O_CREAT | VFS_O_TRUNC, &W) != SUCCESS) {
        VfsInodeUnref(EtcDir);
        return -1;
    }
    VfsInodeUnref(EtcDir);
    UINT32 Written = 0;
    VfsWrite(W, Out, (UINT32)OutLen, &Written);
    VfsClose(W);

    UserLoadFromRoot();
    StdOutPrintf("user passwd: updated password for '%s'\n", Target);
    return 0;
}

/* ============================================================================
 * list
 * ============================================================================ */

STATIC INT UserList(VOID) {
    UserDump();
    return 0;
}

/* ============================================================================
 * help
 * ============================================================================ */

STATIC VOID UserHelp(VOID) {
    StdOutPrintf("\n");
    StdOutPrintf("Usage: user <command> [args]\n");
    StdOutPrintf("\n");
    StdOutPrintf("  user list                         list all users\n");
    StdOutPrintf("  user add <name> <uid> <gid> [home] [shell]\n");
    StdOutPrintf("                                    create a user (root only);\n");
    StdOutPrintf("                                    also grants sudo via /etc/sudoers\n");
    StdOutPrintf("  user del <name>                   delete a user (root only);\n");
    StdOutPrintf("                                    also removes sudo grants\n");
    StdOutPrintf("  user passwd [<name>]              change password\n");
    StdOutPrintf("  user setuproot                    create /etc/passwd, /etc/group,\n");
    StdOutPrintf("                                    /etc/shadow, /etc/sudoers,\n");
    StdOutPrintf("                                    /home/root, /home/guest\n");
    StdOutPrintf("                                    (guest allowed only if /etc/passwd\n");
    StdOutPrintf("                                     does not exist yet)\n");
    StdOutPrintf("\n");
}

/* ============================================================================
 * Handler
 * ============================================================================ */

INT CmdUserHandler(INT ArgC, const CHAR *ArgV[]) {
    if (ArgC < 2) {
        UserHelp();
        return 0;
    }

    const CHAR *Sub = ArgV[1];

    if (StrCmp(Sub, "list") == 0 || StrCmp(Sub, "ls") == 0) {
        return UserList();
    }
    if (StrCmp(Sub, "add") == 0) {
        return UserAdd(ArgC, ArgV);
    }
    if (StrCmp(Sub, "del") == 0 || StrCmp(Sub, "remove") == 0) {
        return UserDel(ArgC, ArgV);
    }
    if (StrCmp(Sub, "passwd") == 0) {
        return UserPasswd(ArgC, ArgV);
    }
    if (StrCmp(Sub, "setuproot") == 0) {
        return UserSetupRoot(ArgC, ArgV);
    }
    if (StrCmp(Sub, "help") == 0 || StrCmp(Sub, "-h") == 0 ||
        StrCmp(Sub, "--help") == 0) {
        UserHelp();
        return 0;
    }

    StdErrPrintf("user: unknown subcommand '%s'\n", Sub);
    StdOutPrintf("Try 'user help'\n");
    return -1;
}

INT CmdUserRegister(VOID) {
    return CmdRegisterBuiltin("user", "Manage users", CmdUserHandler);
}
