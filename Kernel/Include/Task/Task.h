#pragma once

#include <Task/Frame.h>
#include <Fs/FdTable.h>
#include <KObj/KObj.h>
#include <Signal.h>
#include <Fs/Vfs.h>
#include <Types.h>
#include <User.h>

typedef enum {
    TASK_RUNNING,
    TASK_READY,
    TASK_BLOCKED,
    TASK_ZOMBIE
} TaskState;

typedef struct {
    INT Pid;
    TaskState State;
    CHAR Name[32];
} TaskInfo;

typedef struct {
    INT      Pid;
    TaskState State;
    CHAR     Name[32];
    INT      Nice;
    UINT32   Weight;
    UINT64   Vruntime;
    UINT64   ExecTicks;
    INT32    Cpu;
} TaskInfoEx;

typedef struct Task {
    UINT8 FpuState[512] ATTRIBUTE(aligned(16));
    INT Pid;
    INT ParentPid;
    TaskState State;
    TaskFrame *Regs;
    VOID *KernelStack;
    USIZE KernelStackSize;
    INT ExitCode;

    struct Task *ChildList;
    struct Task *ChildNext;
    struct Task *ChildPrev;

    UINT64 FsBase;

    /* Global ring of all tasks (to bypass / kill / list) */
    struct Task *Next;
    /* Local ring runqueue CPU (for scheduling) */
    struct Task *RunNext;

    struct Task *ZombieNext;
    CHAR Name[32];
    VOID *UserData;
    UINT64 *PageTable;
    BOOL IsUser;
    UINT64 BrkStart;
    UINT64 BrkCurrent;
    UINT64 BrkMax;

    /* === CFS === */
    INT      Nice;
    UINT32   Weight;
    UINT64   Vruntime;
    UINT64   ExecTicks;
    UINT64   WakeupTick;
    UINT64   LastRunTick;      /* when was the last time RUNNING */
    BOOL     InRing;           /* physically in the global TaskRing */
    BOOL     OnRunQueue;       /* in per-CPU RunQueue */

    /* === Load balancing === */
    INT32    Cpu;              /* current/last CPU; -1 = migrating */
    UINT32   CpuAffinity;      /* bitmask of valid CPUs; 0 = any */

    KObjHandle KObjHandles[KOBJ_HANDLE_MAX];

    struct KObj *StdoutObj;
    struct KObj *StderrObj;
    struct KObj *StdwarnObj;
    struct KObj *StdinObj;

    FdTable Fds;

    /* UNIX-style credentials. */
    UINT32 Uid;
    UINT32 Gid;
    UINT32 Euid;
    UINT32 Egid;
    UINT32 Suid;
    UINT32 Sgid;
    UINT32 Groups[USER_MAX_GROUPS_PER_TASK];
    UINT32 GroupCount;

    /* === Signals === */
    UINT64       SigPending[1];    /* 64-bit bitmap */
    UINT64       SigBlocked[1];    /* 64-bit bitmap */
    SigAction    SigActions[SIG_MAX];
    SigPending  *SigQueue;
    SpinLock     SigLock;

    struct VfsInode *Cwd;
} ATTRIBUTE(aligned(16)) Task;

#define TASK_ISUSER_OFFSET   OffsetOf(Task, IsUser)
#define TASK_REGS_OFFSET     OffsetOf(Task, Regs)
#define TASKFRAME_RSP        OffsetOf(TaskFrame, Rsp)
#define TASKFRAME_RIP        OffsetOf(TaskFrame, Rip)
#define TASKFRAME_RDI        OffsetOf(TaskFrame, Rdi)
#define TASKFRAME_RSI        OffsetOf(TaskFrame, Rsi)
#define TASKFRAME_RDX        OffsetOf(TaskFrame, Rdx)