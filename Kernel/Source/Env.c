#include <Limine/LimineParse.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Lib/StdIo.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Fs/Vfs.h>
#include <Return.h>
#include <Env.h>

typedef struct {
    CHAR Name[ENV_NAME_MAX];
    CHAR Value[ENV_VALUE_MAX];
    BOOL Used;
} EnvVar;

STATIC EnvVar GEnv[ENV_MAX_VARS];
STATIC BOOL   GEnvReady = FALSE;
STATIC CHAR   GDefaultPath[] = "/bin";

/* ============================================================================
 * Internal: find / alloc
 * ========================================================================== */
STATIC EnvVar *EnvFind(CONST CHAR *Name) {
    if (!Name) return NULLPTR;
    for (UINT32 I = 0; I < ENV_MAX_VARS; I++) {
        if (GEnv[I].Used && StrCmp(GEnv[I].Name, Name) == 0)
            return &GEnv[I];
    }
    return NULLPTR;
}

STATIC EnvVar *EnvAlloc(CONST CHAR *Name) {
    for (UINT32 I = 0; I < ENV_MAX_VARS; I++) {
        if (!GEnv[I].Used) {
            MemSet(&GEnv[I], 0, sizeof(EnvVar));
            StrnCpy(GEnv[I].Name, Name, ENV_NAME_MAX - 1);
            GEnv[I].Used = TRUE;
            return &GEnv[I];
        }
    }
    return NULLPTR;
}

/* ============================================================================
 * Public: init / get / set
 * ========================================================================== */
VOID EnvInit(VOID) {
    MemSet(GEnv, 0, sizeof(GEnv));
    GEnvReady = TRUE;
    EnvSetPath(GDefaultPath);
}

INT EnvSet(CONST CHAR *Name, CONST CHAR *Value) {
    if (!Name || !Name[0]) RETURN(INCORRECT_VALUE);
    EnvVar *V = EnvFind(Name);
    if (!V) V = EnvAlloc(Name);
    if (!V) RETURN(NO_MEMORY);
    StrnCpy(V->Value, Value ? Value : "", ENV_VALUE_MAX - 1);
    V->Value[ENV_VALUE_MAX - 1] = '\0';
    RETURN(SUCCESS);
}

INT EnvUnset(CONST CHAR *Name) {
    EnvVar *V = EnvFind(Name);
    if (!V) RETURN(NOT_FOUND);
    MemSet(V, 0, sizeof(EnvVar));
    RETURN(SUCCESS);
}

CONST CHAR *EnvGet(CONST CHAR *Name) {
    EnvVar *V = EnvFind(Name);
    return V ? V->Value : NULLPTR;
}

CONST CHAR *EnvGetPath(VOID) {
    CONST CHAR *P = EnvGet("PATH");
    return P ? P : GDefaultPath;
}

INT EnvSetPath(CONST CHAR *Path) {
    return EnvSet("PATH", Path ? Path : GDefaultPath);
}

/* ============================================================================
 * Parsing helpers
 * ========================================================================== */
STATIC VOID TrimRight(CHAR *S) {
    USIZE L = StrLen(S);
    while (L > 0 && (S[L-1] == ' ' || S[L-1] == '\t' ||
                     S[L-1] == '\r' || S[L-1] == '\n')) {
        S[--L] = '\0';
    }
}

STATIC VOID TrimLeft(CHAR **S) {
    while (**S == ' ' || **S == '\t') (*S)++;
}

STATIC VOID EnvParseLine(CHAR *Line) {
    TrimRight(Line);
    CHAR *P = Line;
    TrimLeft(&P);
    if (!*P || *P == '#' || *P == ';') return;

    CHAR *Eq = StrChr(P, '=');
    if (!Eq) return;
    *Eq = '\0';

    CHAR *Name = P;
    CHAR *Value = Eq + 1;

    TrimRight(Name);
    TrimLeft(&Value);

    USIZE VL = StrLen(Value);
    if (VL >= 2 && ((Value[0] == '"'  && Value[VL-1] == '"') ||
                    (Value[0] == '\'' && Value[VL-1] == '\''))) {
        Value[VL-1] = '\0';
        Value++;
    }

    EnvSet(Name, Value);
}

/*
 * EnvParseBuffer — parse key=value lines from an in-memory buffer.
 * Used both by EnvLoadRoot (file on disk) and by the Limine-module
 * fallback (env.conf embedded in the ISO as a module).
 */
VOID EnvParseBuffer(CONST CHAR *Buf, USIZE Len) {
    if (!Buf || Len == 0) return;

    CHAR *Copy = (CHAR *)MemoryAllocate(Len + 1);
    if (!Copy) return;
    MemCpy(Copy, Buf, Len);
    Copy[Len] = '\0';

    CHAR *Save = NULLPTR;
    CHAR *Line = StrTokR(Copy, "\n", &Save);
    while (Line) {
        EnvParseLine(Line);
        Line = StrTokR(NULLPTR, "\n", &Save);
    }
    MemoryFree(Copy);
}

/* ============================================================================
 * EnvLoadRoot — load /etc/env.conf
 *
 * Priority:
 *   1. <CWD>/etc/env.conf   (root volume, after Main.c VfsCd)
 *   2. /etc/env.conf         (absolute, namespace root)
 *   3. Limine module "env.conf"  (embedded in ISO, parsed from memory)
 *   4. Defaults              (PATH=/bin)
 *
 * USER.iso no longer exists. If the root volume has not been set up
 * yet (first boot, no disk.cfg), we fall back to the module.
 * ========================================================================== */
VOID EnvLoadRoot(VOID) {
    if (!GEnvReady) EnvInit();
    if (!VfsRootInode) {
        StdWarnPrintf("env: VFS not ready, using defaults\n");
        return;
    }

    VfsFile *F = NULLPTR;
    INT Rc = NOT_FOUND;

    /* Strip leading '/' so that VfsWalk treats the path as
     * volume-relative. */
    CONST CHAR *Rel = ENV_FILE_PATH;
    if (Rel[0] == '/') Rel++;

    /* 1. Relative to CWD (root volume). */
    VfsInode *Base = VfsCurrentDir ? VfsCurrentDir : VfsRootInode;
    Rc = VfsOpen(Base, Rel, VFS_O_READ, &F);

    /* 2. Namespace root (absolute). */
    if (Rc != SUCCESS) {
        Rc = VfsOpen(VfsRootInode, ENV_FILE_PATH, VFS_O_READ, &F);
    }

    /* 3. Not on disk — try Limine module. */
    if (Rc != SUCCESS) {
        struct limine_file *EnvMod = LimineFindModuleByString("env.conf");
        if (!EnvMod) EnvMod = LimineFindModuleByPath("env.conf");
        if (EnvMod && EnvMod->address && EnvMod->size > 0) {
            EnvParseBuffer((CONST CHAR *)EnvMod->address, EnvMod->size);
            if (!EnvGet("PATH")) EnvSetPath(GDefaultPath);
            StdOutPrintf("env: loaded env.conf from Limine module "
                         "(PATH=%s)\n", EnvGetPath());
            return;
        }
        StdOutPrintf("env: %s not found, using defaults\n",
                     ENV_FILE_PATH);
        return;
    }

    /* 4. Read file from VFS. */
    UINT64 Size = F->FInode ? F->FInode->ISize : 0;
    if (Size == 0 || Size > 64 * 1024) {
        VfsClose(F);
        StdWarnPrintf("env: %s is empty or too large\n", ENV_FILE_PATH);
        return;
    }

    CHAR *Buf = (CHAR *)MemoryAllocate((USIZE)Size + 1);
    if (!Buf) { VfsClose(F); return; }

    UINT32 Got = 0;
    Rc = VfsRead(F, Buf, (UINT32)Size, &Got);
    VfsClose(F);
    if (Rc != SUCCESS || Got == 0) { MemoryFree(Buf); return; }
    Buf[Got] = '\0';

    EnvParseBuffer(Buf, Got);
    MemoryFree(Buf);

    if (!EnvGet("PATH")) EnvSetPath(GDefaultPath);
    StdOutPrintf("env: loaded %s (PATH=%s)\n",
                 ENV_FILE_PATH, EnvGetPath());
}

/* ============================================================================
 * PATH resolution
 * ========================================================================== */
STATIC INT EnvBuildCandidate(CONST CHAR *Dir, CONST CHAR *Name,
                             CHAR *Out, USIZE OutSize) {
    if (StrStr(Dir, "::") != NULLPTR) {
        USIZE L = StrLen(Dir);
        if (L > 0 && Dir[L - 1] == '/')
            SnPrintf(Out, OutSize, "%s%s", Dir, Name);
        else
            SnPrintf(Out, OutSize, "%s/%s", Dir, Name);
        RETURN(SUCCESS);
    }
    CONST CHAR *Root = VfsCurrentDrive;
    CHAR First[DRIVE_NAME_MAX];
    if (!Root[0]) {
        if (VfsGetFirstDriveName(First, sizeof(First)) != SUCCESS)
            RETURN(NO_OBJECT);
        Root = First;
    }
    SnPrintf(Out, OutSize, "%s::/%s/%s", Root, Dir, Name);
    RETURN(SUCCESS);
}

STATIC BOOL EnvIsExecutable(CONST CHAR *Path) {
    VfsInode *Ino = NULLPTR;
    INT Rc = VfsWalk(VfsRootInode, Path, &Ino);
    if (Rc != SUCCESS && VfsCurrentDir)
        Rc = VfsWalk(VfsCurrentDir, Path, &Ino);
    if (Rc != SUCCESS) return FALSE;
    BOOL Ok = (Ino->IMode == FT_REG_FILE);
    VfsInodeUnref(Ino);
    return Ok;
}

STATIC INT EnvTryPathEntry(CONST CHAR *Dir, CONST CHAR *Name,
                           CHAR *Out, USIZE OutSize) {
    CONST CHAR *Clean = Dir;
    if (Clean[0] == '/' && StrStr(Dir, "::") == NULLPTR) Clean++;

    CHAR Candidate[PATH_MAX];
    INT Rc = EnvBuildCandidate(Clean, Name, Candidate, sizeof(Candidate));
    if (Rc != SUCCESS) RETURN(Rc);

    if (EnvIsExecutable(Candidate)) {
        StrnCpy(Out, Candidate, OutSize - 1);
        Out[OutSize - 1] = '\0';
        RETURN(SUCCESS);
    }

    CHAR CandidateElf[PATH_MAX];
    SnPrintf(CandidateElf, sizeof(CandidateElf), "%s.elf", Candidate);
    if (EnvIsExecutable(CandidateElf)) {
        StrnCpy(Out, CandidateElf, OutSize - 1);
        Out[OutSize - 1] = '\0';
        RETURN(SUCCESS);
    }
    RETURN(NOT_FOUND);
}

INT EnvFindInModules(CONST CHAR *Name, CHAR *OutModuleName, USIZE OutSize) {
    if (!Name || !OutModuleName || OutSize == 0)
        RETURN(INCORRECT_VALUE);
    
    UINT64 ModCount = LimineGetModuleCount();
    for (UINT64 I = 0; I < ModCount; I++) {
        struct limine_file *Mod = LimineGetModule(I);
        if (!Mod || !Mod->address || Mod->size == 0)
            continue;
        
        /* Check by module_string */
        if (Mod->string && StrCmp(Mod->string, Name) == 0) {
            StrnCpy(OutModuleName, Name, OutSize - 1);
            OutModuleName[OutSize - 1] = '\0';
            RETURN(SUCCESS);
        }
        
        /* Check by basename of path */
        if (Mod->path) {
            CONST CHAR *Base = Mod->path;
            for (CONST CHAR *P = Mod->path; *P; P++) {
                if (*P == '/' || *P == '\\') Base = P + 1;
            }
            if (StrCmp(Base, Name) == 0) {
                StrnCpy(OutModuleName, Base, OutSize - 1);
                OutModuleName[OutSize - 1] = '\0';
                RETURN(SUCCESS);
            }
        }
    }
    
    RETURN(NOT_FOUND);
}

INT EnvResolveExec(CONST CHAR *Name, CHAR *OutPath, USIZE OutSize) {
    if (!Name || !OutPath || OutSize == 0)
        RETURN(INCORRECT_VALUE);
    if (!GEnvReady) EnvInit();
    
    /* 1. Try PATH (normal logic) */
    CONST CHAR *Path = EnvGetPath();
    CHAR PathCopy[ENV_PATH_MAX];
    StrnCpy(PathCopy, Path, sizeof(PathCopy) - 1);
    PathCopy[sizeof(PathCopy) - 1] = '\0';
    
    CHAR *P = PathCopy;
    while (*P) {
        CHAR *Start = P;
        while (*P) {
            if (*P == ':') {
                if (P[1] == ':') { P += 2; continue; }
                break;
            }
            P++;
        }
        BOOL HaveSep = (*P == ':');
        *P = '\0';
        P++;
        if (Start[0]) {
            if (EnvTryPathEntry(Start, Name, OutPath, OutSize) == SUCCESS)
                RETURN(SUCCESS);
        }
        if (!HaveSep) break;
    }
    
    /* 2. Try absolute/relative paths */
    if (Name[0] == '/' || StrStr(Name, "::")) {
        if (EnvIsExecutable(Name)) {
            StrnCpy(OutPath, Name, OutSize - 1);
            OutPath[OutSize - 1] = '\0';
            RETURN(SUCCESS);
        }
    }
    if (EnvIsExecutable(Name)) {
        StrnCpy(OutPath, Name, OutSize - 1);
        OutPath[OutSize - 1] = '\0';
        RETURN(SUCCESS);
    }
    {
        CHAR WithExt[PATH_MAX];
        SnPrintf(WithExt, sizeof(WithExt), "%s.elf", Name);
        if (EnvIsExecutable(WithExt)) {
            StrnCpy(OutPath, WithExt, OutSize - 1);
            OutPath[OutSize - 1] = '\0';
            RETURN(SUCCESS);
        }
    }
    
    /* 3. NEW: Try Limine modules */
    CHAR ModuleName[NAME_MAX + 1];
    if (EnvFindInModules(Name, ModuleName, sizeof(ModuleName)) == SUCCESS) {
        /* Return special path format: "module:<name>" */
        SnPrintf(OutPath, OutSize, "module:%s", ModuleName);
        RETURN(SUCCESS);
    }
    
    RETURN(NOT_FOUND);
}

/* ============================================================================
 * Diagnostics
 * ========================================================================== */
VOID EnvDump(VOID) {
    StdOutPrintf("\nEnvironment:\n");
    for (UINT32 I = 0; I < ENV_MAX_VARS; I++) {
        if (!GEnv[I].Used) continue;
        StdOutPrintf("  %-16s = %s\n", GEnv[I].Name, GEnv[I].Value);
    }
    StdOutPrintf("\n");
}