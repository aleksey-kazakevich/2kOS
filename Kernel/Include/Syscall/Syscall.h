#pragma once

#include <Syscall/Internal.h>
#include <Types.h>

/* Public API. */
VOID   SyscallInit(VOID);
UINT64 SyscallHandler(UINT64 Num, UINT64 Arg1, UINT64 Arg2, UINT64 Arg3,
                      UINT64 Arg4, UINT64 Arg5, UINT64 Arg6);
INT    SyscallRegister(UINT64 Num, SyscallFunction Func);