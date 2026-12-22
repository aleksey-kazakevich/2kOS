#pragma once

#include <Types.h>

/*
 * TaskFrame — saved CPU registers for a task.
 * Extracted into its own header to break the circular dependency
 * between Scheduler.h, Task.h, and Signal.h.
 *
 * The layout MUST match what SyscallHandler.asm and ScheduleFromIsr expect.
 */
typedef struct TaskFrame {
    UINT64 Rax;
    UINT64 Rcx;
    UINT64 Rdx;
    UINT64 Rbx;
    UINT64 Rbp;
    UINT64 Rsi;
    UINT64 Rdi;
    UINT64 R8;
    UINT64 R9;
    UINT64 R10;
    UINT64 R11;
    UINT64 R12;
    UINT64 R13;
    UINT64 R14;
    UINT64 R15;
    UINT64 Rip;
    UINT64 Cs;
    UINT64 Rflags;
    UINT64 Rsp;
    UINT64 Ss;
} TaskFrame;
