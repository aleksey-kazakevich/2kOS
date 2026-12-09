#pragma once

#include <Interrupt.h>
#include <Types.h>

VOID FatalImpl(CONST CHAR *Message, CONST CHAR *File, INT Line, CONST CHAR *Func, UINTPTR CallerRip);
VOID FatalWithFrame(CONST CHAR *Message, InterruptFrame *Frame, CONST CHAR *File, INT Line, CONST CHAR *Func);

#define Fatal(Message) FatalImpl(Message, __FILE__, __LINE__, __func__, (UINTPTR)__builtin_return_address(0))
#define FatalF(Message, Frame) FatalWithFrame(Message, Frame, __FILE__, __LINE__, __func__)