#pragma once

#include <Lib/StdArg.h>
#include <Types.h>

INT VsnPrintf(CHAR *Str, USIZE Size, CONST CHAR *Fmt, VA_LIST Args);
INT SnPrintf(CHAR *Str, USIZE size, CONST CHAR *Fmt, ...);
INT SPrintf(CHAR *Str, CONST CHAR *Fmt, ...);