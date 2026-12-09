#pragma once

#include <Types.h>

/* Available cmdline parameters nobootscreen */

// Get the raw command line string (from Limine or other source)
CONST CHAR* CmdLineGetRaw(VOID);

// Check if a parameter exists
BOOL CmdLineHasParam(CONST CHAR *Param);

// Get boolean value: 1/0, true/false, on/off, yes/no
// Returns default value if parameter not found
BOOL CmdLineGetBool(CONST CHAR *Param, BOOL Default);

// Get integer value
// Returns default value if parameter not found or invalid
INT CmdLineGetInt(CONST CHAR *Param, INT Default);

// Get string value
// Returns default string if parameter not found
CONST CHAR* CmdLineGetString(CONST CHAR *Param, CONST CHAR *Default);

// Get hex value (e.g., "0x1000" or "1000")
// Returns default value if parameter not found or invalid
UINT64 CmdLineGetHex(CONST CHAR *Param, UINT64 Default);

// Check if a parameter is present without value (e.g., "quiet")
BOOL CmdLineIsFlagSet(CONST CHAR *Param);

// Set the command line string
VOID CmdLineSet(CONST CHAR *CmdLine);

// Parse command line and store parsed values
VOID CmdLineInit(VOID);