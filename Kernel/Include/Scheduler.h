#pragma once

#include <Task/Task.h>
#include <Types.h>
#include <List.h>

#define USER_CS   0x1B
#define USER_SS   0x23
#define KERNEL_CS 0x08
#define KERNEL_SS 0x10

#define KSTACK_SIZE (16 * 1024)

#define X86_EFLAGS_IF     (1ULL << 9)
#define X86_EFLAGS_FIXED  (1ULL << 1)

/* ============================================================================ CFS-like scheduler: priorities via nice and weights ============================================================================ */

#define NICE_MIN        (-20)
#define NICE_MAX        ( 19)
#define NICE_DEFAULT    (  0)
#define NICE_LEVELS     (NICE_MAX - NICE_MIN + 1)   /* 40 */

#define NICE_0_WEIGHT   (1024ULL)

extern CONST UINT32 GSchedWeights[NICE_LEVELS];

STATIC INLINE UINT32 NiceToWeight(INT Nice) {
    if (Nice < NICE_MIN) Nice = NICE_MIN;
    if (Nice > NICE_MAX) Nice = NICE_MAX;
    return GSchedWeights[Nice - NICE_MIN];
}

STATIC INLINE INT WeightToNice(UINT32 Weight) {
    for (INT I = 0; I < NICE_LEVELS; I++) {
        if (GSchedWeights[I] == Weight) return I + NICE_MIN;
    }
    for (INT I = NICE_LEVELS - 1; I >= 0; I--) {
        if (GSchedWeights[I] <= Weight) return I + NICE_MIN;
    }
    return NICE_MAX;
}

VOID SchedulerInit(VOID);
VOID SchedulerInitPerCpu(UINT32 CpuIndex);   /* called from SmpInit/ApEntry */

INT TaskCreate(VOID (*Entry)(VOID), USIZE StackSize, CONST CHAR *Name);
INT TaskCreateEx(VOID (*Entry)(VOID), USIZE StackSize, CONST CHAR *Name, VOID *UserData);

INT UserTaskCreate(CONST VOID *Image,
                   USIZE ImageSize,
                   USIZE UserStackSize,
                   USIZE KernelStackSize,
                   INT ArgC,
                   UINTPTR ArgvUserPtr,
                   CONST CHAR *Name);

INT TaskList(TaskInfo *Buf, USIZE Max);
INT TaskListEx(TaskInfoEx *Buf, USIZE Max);
INT TaskStop(int Pid);
VOID TaskExit(int ExitCode);
VOID FreeTaskResources(Task *T);
VOID ReapZombies(VOID);
VOID ScheduleFromIsr(UINT64 *Regs, UINT64 **OutRegsPtr);
Task *GetCurrentTask(VOID);
BOOL TaskIsAlive(int Pid);

/* === CFS: Priority management === */
INT  TaskSetNice(INT Pid, INT Nice);
INT  TaskGetNice(INT Pid);
VOID TaskSetNiceSelf(INT Nice);

TaskFrame *PrepareInitialStack(UINT64 Entry,
                               VOID *KernelStackTop,
                               UINT64 UserOrKernelRsp,
                               INT ArgC,
                               UINTPTR ArgvPtr,
                               BOOL UserMode);

VOID UpdateKernelStack(UINT64 KernelStackTop);
VOID *AllocKernelStack(USIZE Bytes, USIZE *OutSize);

INT SchedulerKill(int Pid);
INT SchedulerKillCurrent(VOID);
BOOL IsAddressInUserSpace(UINT64 Addr);
BOOL IsCurrentFromUser(VOID);

INT UserTaskCreateFromPageTable(UINT64 *Pml4,
                                 UINT64 Entry,
                                 UINT64 UserSp,
                                 UINT64 HeapStart,
                                 CONST CHAR *Name);

VOID TaskBlock(VOID);
VOID TaskWakeup(Task *T);

/* === SMP: migration and balancing === */

/*
 * Explicit migration of the task to the specified CPU.
 * Returns SUCCESS or error code.
 */
INT SchedMigrateTask(Task *T, INT TargetCpu);

/* Select the CPU for a new/awake task. */
INT SchedPickCpuForTask(Task *T);

/* Periodic balancing is called from the tick. */
VOID SchedLoadBalance(VOID);

/* The idle CPU drags the task from the busiest one. */
BOOL SchedIdleBalance(VOID);

/*
   Install affinity.
   Mask = 0 -> any CPU.
 */
INT SchedSetAffinity(INT Pid, UINT32 Mask);
UINT32 SchedGetAffinity(INT Pid);

/* Diagnostics. */
VOID SchedDumpRunQueues(VOID);

/* === SMP-specific === */

/* Global InitTask (BSP) */
EXTERN(Task, InitTask);

/* Global list of all tasks */
EXTERN(Task, *TaskRing);

EXTERN(SpinLock, GSchedLock);