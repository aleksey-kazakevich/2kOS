#include <Security/Session.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Scheduler.h>
#include <Lib/StdIo.h>
#include <Io/StdErr.h>
#include <Basecon.h>
#include <Return.h>
#include <Fs/Vfs.h>
#include <Cmd.h>
#include <Env.h>

STATIC ListHead GCmdList;
STATIC UINT32 GCmdCount = 0;
STATIC BOOL GInitialized = FALSE;

STATIC VOID CmdStripNewline(CHAR *Str) {
    if (!Str) return;
    USIZE Len = StrLen(Str);
    while (Len > 0 && (Str[Len-1] == '\n' || Str[Len-1] == '\r')) {
        Str[--Len] = '\0';
    }
}

STATIC INT CmdParseArguments(CONST CHAR *CmdLine, CONST CHAR **ArgV, INT MaxArgs) {
    if (!CmdLine || !ArgV || MaxArgs < 1) return -1;
    
    INT ArgC = 0;
    CONST CHAR *Pos = CmdLine;
    BOOL InArg = FALSE;
    CONST CHAR *ArgStart = NULLPTR;
    
    while (*Pos && ArgC < MaxArgs) {
        if (*Pos == ' ' || *Pos == '\t') {
            if (InArg) {
                // Completing the argument
                USIZE Len = Pos - ArgStart;
                CHAR *Arg = (CHAR*)MemoryAllocate(Len + 1);
                if (!Arg) return -1;
                MemCpy(Arg, ArgStart, Len);
                Arg[Len] = '\0';
                ArgV[ArgC++] = Arg;
                InArg = FALSE;
            }
        } else {
            if (!InArg) {
                ArgStart = Pos;
                InArg = TRUE;
            }
        }
        Pos++;
    }
    
    // The last argument
    if (InArg && ArgC < MaxArgs) {
        USIZE Len = Pos - ArgStart;
        CHAR *Arg = (CHAR*)MemoryAllocate(Len + 1);
        if (!Arg) return -1;
        MemCpy(Arg, ArgStart, Len);
        Arg[Len] = '\0';
        ArgV[ArgC++] = Arg;
    }
    
    return ArgC;
}

STATIC VOID CmdFreeArguments(INT ArgC, CONST CHAR **ArgV) {
    for (INT I = 0; I < ArgC; I++) {
        MemoryFree((VOID*)ArgV[I]);
    }
}

STATIC INT CmdRegisterInternal(CONST CHAR *Name, CONST CHAR *Description, CmdHandler Handler) {
    if (!Name || !Handler) RETURN(NO_OBJECT);
    if (CmdFind(Name)) RETURN(ALREADY_EXISTS);
    
    CmdCommand *Cmd = (CmdCommand*)MemoryAllocate(sizeof(CmdCommand));
    if (!Cmd) RETURN(NO_MEMORY);
    
    Cmd->Name = Name;
    Cmd->Description = Description;
    Cmd->Handler = Handler;
    Cmd->Builtin = TRUE;
    
    ListAddTail(&GCmdList, &Cmd->Node);
    GCmdCount++;
    
    return SUCCESS;
}

VOID CmdInit(VOID) {
    if (GInitialized) return;
    
    ListInit(&GCmdList);
    GCmdCount = 0;
    GInitialized = TRUE;
}

INT CmdRegisterBuiltin(CONST CHAR *Name, CONST CHAR *Description, CmdHandler Handler) {
    if (!GInitialized) return NO_OBJECT;
    return CmdRegisterInternal(Name, Description, Handler);
}

INT CmdUnregisterBuiltin(CONST CHAR *Name) {
    if (!GInitialized || !Name) RETURN(NO_OBJECT);
    
    ListHead *Pos, *Next;
    ListForEachSafe(Pos, Next, &GCmdList) {
        CmdCommand *Cmd = ListEntry(Pos, CmdCommand, Node);
        if (StrCmp(Cmd->Name, Name) == 0) {
            ListDel(&Cmd->Node);
            MemoryFree(Cmd);
            GCmdCount--;
            RETURN(SUCCESS);
        }
    }
    
    RETURN(NOT_FOUND);
}

CmdCommand* CmdFind(CONST CHAR *Name) {
    if (!GInitialized || !Name) return NULLPTR;
    
    ListHead *Pos;
    ListForEach(Pos, &GCmdList) {
        CmdCommand *Cmd = ListEntry(Pos, CmdCommand, Node);
        if (StrCmp(Cmd->Name, Name) == 0) {
            return Cmd;
        }
    }
    
    return NULLPTR;
}

INT CmdExecuteParts(INT ArgC, CONST CHAR *ArgV[]) {
    if (!GInitialized || !ArgV || ArgC <= 0) RETURN(NO_OBJECT);

    /* Builtin command? */
    CmdCommand *Cmd = CmdFind(ArgV[0]);
    if (Cmd) {
        return Cmd->Handler(ArgC, ArgV);
    }

    /*
     * Not a builtin — resolve ArgV[0] through PATH and dispatch
     * through "run" so ELF loading stays in one place.
     */
    CHAR ElfPath[PATH_MAX];
    if (EnvResolveExec(ArgV[0], ElfPath, sizeof(ElfPath)) != SUCCESS) {
        StdErrPrintf("command not found: %s\n", ArgV[0]);
        RETURN(NOT_FOUND);
    }

    CmdCommand *Run = CmdFind("run");
    if (!Run) {
        StdErrPrintf("internal: 'run' command not registered\n");
        RETURN(NOT_FOUND);
    }

    CONST CHAR *RunArgV[16];
    INT RunArgC = 0;
    RunArgV[RunArgC++] = "run";
    RunArgV[RunArgC++] = ElfPath;
    for (INT I = 1; I < ArgC && RunArgC < 16; I++) {
        RunArgV[RunArgC++] = ArgV[I];
    }

    return Run->Handler(RunArgC, RunArgV);
}

INT CmdExecute(CONST CHAR *CmdLine) {
    if (!GInitialized || !CmdLine) RETURN(NO_OBJECT);
    if (!CmdLine[0]) RETURN(SUCCESS);

    CHAR Buffer[256];
    StrnCpy(Buffer, CmdLine, sizeof(Buffer) - 1);
    Buffer[sizeof(Buffer) - 1] = '\0';
    CmdStripNewline(Buffer);

    CONST CHAR *ArgV[16];
    INT ArgC = CmdParseArguments(Buffer, ArgV, 16);
    if (ArgC <= 0) RETURN(INCORRECT_VALUE);

    INT Result = CmdExecuteParts(ArgC, ArgV);
    CmdFreeArguments(ArgC, ArgV);
    return Result;
}

CmdCommand* CmdGetFirst(VOID) {
    if (!GInitialized || ListEmpty(&GCmdList)) return NULLPTR;
    return ListEntry(GCmdList.Next, CmdCommand, Node);
}

CmdCommand* CmdGetNext(CmdCommand *Cmd) {
    if (!Cmd || Cmd->Node.Next == &GCmdList) return NULLPTR;
    return ListEntry(Cmd->Node.Next, CmdCommand, Node);
}

UINT32 CmdGetCount(VOID) {
    return GCmdCount;
}

VOID CmdBaseconHandler(CONST CHAR *Input, VOID *UserData) {
    (VOID)UserData;

    if (!Input || !Input[0]) {
        /* Empty line — just re-arm the prompt. */
        BaseconInputStart();
        return;
    }

    if (StrCaseCmp(Input, "exit") == 0 ||
        StrCaseCmp(Input, "logout") == 0) {
        /* Let ksession pick this up. Do NOT call BaseconInputStart. */
        SessionRequestLogout();
        return;
    }

    CmdExecute(Input);

    BaseconInputStart();
}