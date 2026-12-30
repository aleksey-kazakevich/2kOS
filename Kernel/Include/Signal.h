#pragma once

#include <Interrupt.h>
#include <Types.h>

struct Task;  // Forward declaration

/* Signal numbers */
#define SIGHUP     1
#define SIGINT     2
#define SIGQUIT    3
#define SIGILL     4
#define SIGTRAP    5
#define SIGABRT    6
#define SIGBUS     7
#define SIGFPE     8
#define SIGKILL    9
#define SIGUSR1   10
#define SIGSEGV   11
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGTERM   15
#define SIGSTKFLT 16
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGTTIN   21
#define SIGTTOU   22
#define SIGURG    23
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 26
#define SIGPROF   27
#define SIGWINCH  28
#define SIGIO     29
#define SIGPWR    30
#define SIGSYS    31
#define SIGRTMIN  34
#define SIGRTMAX  64
#define SIG_MAX   64

/* sa_flags */
#define SA_NOCLDSTOP  0x00000001
#define SA_NOCLDWAIT  0x00000002
#define SA_SIGINFO    0x00000004
#define SA_ONSTACK    0x08000000
#define SA_RESTART    0x10000000
#define SA_NODEFER    0x40000000
#define SA_RESETHAND  0x80000000
#define SA_RESTORER   0x04000000

/* Special handler values */
#define SIG_DFL  ((UINT64)0)
#define SIG_IGN  ((UINT64)1)

/* User-space visible sigaction (matches Linux layout exactly).
 * This is what user-space passes to rt_sigaction. */
typedef struct {
    UINT64 SaHandler;   /* SIG_DFL=0, SIG_IGN=1, or user ptr */
    UINT64 SaFlags;
    UINT64 SaRestorer;  /* glibc restorer trampoline */
    UINT64 SaMask[1];   /* 64-bit signal mask */
} UserSigAction;

/* Kernel-side sigaction (internal representation) */
typedef struct {
    UINT64 Handler;
    UINT64 Flags;
    UINT64 Restorer;
    UINT64 Mask;
} SigAction;

/* Pending signal entry */
typedef struct SigPending {
    INT                  Sig;
    INT                  Code;
    UINT32               SenderPid;
    struct SigPending   *Next;
} SigPending;

/*
 * Signal frame layout on user stack:
 *   [RtSigFrame]
 *     - UContext (saved registers)
 *     - SigInfo
 *     - Pretcode (trampoline: mov rax,15; syscall)
 */
typedef struct {
    UINT64 UContextFlags;
    UINT64 UContextLink;
    UINT64 StackSSSp;
    UINT64 StackSSSize;
    UINT64 StackSSFlags;
    UINT64 SigMask[1];
    UINT64 GRegs[27];
    UINT64 FpState[64];
} UContext;

typedef struct {
    INT32  SiSigno;
    INT32  SiErrno;
    INT32  SiCode;
    union {
        struct { UINT32 Pid; UINT32 Uid; } Kill;
        INT32 Pad[28];
    } Sifields;
} SigInfo;

typedef struct {
    UINT64        Pretcode;
    UContext      Uc;
    SigInfo       Info;
} RtSigFrame;

/* Public API */
VOID  SignalInitTask(struct Task *T);
VOID  SignalFreeTask(struct Task *T);
INT   SignalSend(INT Pid, INT Sig, INT Code, UINT32 SenderPid);
INT   SignalSendToTask(struct Task *T, INT Sig, INT Code, UINT32 SenderPid);
BOOL  SignalHasPending(struct Task *T);
INT SignalDeliver(struct Task *T, InterruptFrame *Frame,
                  UINT64 *OutRsp, UINT64 *OutRip,
                  UINT64 *OutRdi, UINT64 *OutRsi, UINT64 *OutRdx);
VOID  SignalCheckAndDeliver(VOID *FramePtr);