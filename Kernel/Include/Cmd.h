#pragma once

#include <Types.h>
#include <List.h>

typedef INT (*CmdHandler)(INT ArgC, CONST CHAR *ArgV[]);

// The structure of the built‑in command
typedef struct CmdCommand {
    ListHead Node;              // For a linked list
    CONST CHAR *Name;           // Command name (e.g., "help")
    CONST CHAR *Description;    // Brief description (for help)
    CmdHandler Handler;         // Handler function
    BOOL Builtin;              // TRUE = built‑in, FALSE = external (for the future)
} CmdCommand;

// Initialization of the command system (call at startup)
VOID CmdInit(VOID);

// Register the built‑in command
INT CmdRegisterBuiltin(CONST CHAR *Name, CONST CHAR *Description, CmdHandler Handler);

// Delete the built‑in command
INT CmdUnregisterBuiltin(CONST CHAR *Name);

// Find the team by name
CmdCommand* CmdFind(CONST CHAR *Name);

// Execute the command line by line
// Returns: the command completion code or -1 if the command is not found
INT CmdExecute(CONST CHAR *CmdLine);

// Get a list of all commands (for help)
CmdCommand* CmdGetFirst(VOID);
CmdCommand* CmdGetNext(CmdCommand *Cmd);

// The number of registered teams
UINT32 CmdGetCount(VOID);

// Print the list of commands in Basecon
VOID CmdPrintList(VOID);

// Input handler from Basecon
VOID CmdBaseconHandler(CONST CHAR *Input, VOID *UserData);

/*
 * CmdExecuteParts — execute an already-parsed argument vector.
 *
 * Same dispatch rules as CmdExecute (builtin -> handler, otherwise
 * PATH-resolved ELF via "run"), but takes ArgC/ArgV directly. Used by
 * sudo, which must not re-tokenise the inner command line.
 *
 * ArgV[0] is the command name, ArgV[1..ArgC-1] are its arguments.
 * Returns the command exit code, or a negative error value.
 */
INT CmdExecuteParts(INT ArgC, CONST CHAR *ArgV[]);
