#include <Limine/LimineParse.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Cmd.h>
#include <Return.h>

/* ============================================================================
* STARTUP module handling
*
* The STARTUP module is passed by Limine as a regular module with
* module_string = "STARTUP".  We find it via LimineFindModuleByString(),
* parse its contents line by line, and execute each "run <app>" command
* through the existing Cmd subsystem (non-blocking — each "run" spawns
* a new task and returns immediately).
* ========================================================================== */

STATIC struct limine_file *GStartupModule = NULLPTR;

/*
* Find the STARTUP module in the Limine module list.
* Called once during boot, after modules are loaded.
*/
VOID StartupFindModule(VOID) {
    GStartupModule = LimineFindModuleByString("STARTUP");
    if (!GStartupModule) {
        GStartupModule = LimineFindModuleByPath("STARTUP");
    }

    if (GStartupModule && GStartupModule->address && GStartupModule->size > 0) {
        StdOutPrintf("startup: found module (%u bytes)\n",
                     (UINT32)GStartupModule->size);
    } else {
        GStartupModule = NULLPTR;
        StdOutPrintf("startup: no STARTUP module found\n");
    }
}

/*
* Execute a single line from STARTUP.
* Format: "run <app_name> [args...]"
* Anything else is ignored (comments start with '#').
*/
STATIC VOID StartupExecLine(CONST CHAR *Line, UINT32 LineNum) {
    if (!Line || !Line[0]) return;

    /* Skip leading whitespace */
    while (*Line == ' ' || *Line == '\t') Line++;

    /* Skip comments and empty lines */
    if (*Line == '#' || *Line == '\0' || *Line == '\n' || *Line == '\r')
        return;

    /* Strip trailing whitespace / newline */
    CHAR Buf[256];
    USIZE Len = 0;
    while (*Line && *Line != '\n' && *Line != '\r' && Len < sizeof(Buf) - 1) {
        Buf[Len++] = *Line++;
    }
    Buf[Len] = '\0';

    /* Trim trailing spaces */
    while (Len > 0 && (Buf[Len - 1] == ' ' || Buf[Len - 1] == '\t')) {
        Buf[--Len] = '\0';
    }
    if (Len == 0) return;

    /* Pass the whole line to CmdExecute — it parses "run <args>" */
    INT Rc = CmdExecute(Buf);
    if (Rc != SUCCESS) {
        StdErrPrintf("startup:%u: failed to execute '%s' (rc=%d)\n",
                     LineNum, Buf, Rc);
    } else {
        StdOutPrintf("startup:%u: launched '%s'\n", LineNum, Buf);
    }
}

/*
* Parse and execute all commands in the STARTUP module.
* Called from KMain after CmdInit() and all subsystems are ready.
*/
VOID ExecuteStartupCommands(VOID) {
    if (!GStartupModule || !GStartupModule->address || GStartupModule->size == 0) {
        StdOutPrintf("startup: nothing to execute\n");
        return;
    }

    CONST CHAR *Content = (CONST CHAR *)GStartupModule->address;
    UINT64 Size = GStartupModule->size;

    StdOutPrintf("startup: executing commands (%u bytes)\n", (UINT32)Size);

    CONST CHAR *Pos = Content;
    CONST CHAR *End = Content + Size;
    UINT32 LineNum = 0;

    while (Pos < End) {
        CONST CHAR *LineStart = Pos;

        /* Find end of line */
        while (Pos < End && *Pos != '\n') Pos++;

        LineNum++;
        /* Copy line into a null-terminated buffer for CmdExecute */
        CHAR LineBuf[256];
        USIZE LineLen = (USIZE)(Pos - LineStart);
        if (LineLen >= sizeof(LineBuf)) LineLen = sizeof(LineBuf) - 1;
        MemCpy(LineBuf, LineStart, LineLen);
        LineBuf[LineLen] = '\0';

        StartupExecLine(LineBuf, LineNum);

        /* Skip '\n' */
        if (Pos < End) Pos++;
    }

    StdOutPrintf("startup: processed %u line(s)\n", LineNum);
}