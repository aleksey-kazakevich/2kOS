#pragma once

#include <Scheduler.h>
#include <Types.h>

/* ============================================================================
 * Signal numbers (Linux x86_64)
 * ========================================================================== */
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

/* si_code for SIGCHLD */
#define CLD_EXITED    1
#define CLD_KILLED    2
#define CLD_DUMPED    3
#define CLD_TRAPPED   4
#define CLD_STOPPED   5
#define CLD_CONTINUED 6

/* siginfo_t — Linux layout */
typedef struct {
    INT32  SiSigno;
    INT32  SiErrno;
    INT32  SiCode;
    union {
        struct {
            UINT32 Pid;
            UINT32 Uid;
        } Kill;
        struct {
            UINT32 Pid;
            UINT32 Uid;
            INT32  Status;
        } Sigchld;
        struct {
            UINT64 Addr;
        } Sigfault;
        INT32 Pad[28];
    } Sifields;
} SigInfo;

/* ucontext_t — minimal subset for signal delivery */
typedef struct {
    UINT64 UContextFlags;
    UINT64 UContextLink;     /* link to previous context */
    UINT64 StackSSSp;
    UINT64 StackSSSize;
    UINT64 StackSSFlags;
    /* Signal mask */
    UINT64 SigMask[1];       /* 64 bits */
    /* GREGSET: 23 registers + RFLAGS + CS + SS + FS_BASE + GS_BASE + DS + ES + FS + GS */
    UINT64 GRegs[27];
    /* FP state (we don't save/restore it yet) */
    UINT64 FpState[512 / 8];
} UContext;

/* rt_sigframe — what we push on user stack */
typedef struct {
    UContext      Uc;
    SigInfo       Info;
    UINT64        Pretcode;    /* restorer trampoline */
} RtSigFrame;

/* sigaction (user-visible) */
typedef struct {
    UINT64 SaHandler;   /* SIG_DFL=0, SIG_IGN=1, or user ptr */
    UINT64 SaFlags;
    UINT64 SaRestorer;  /* glibc restorer */
    UINT64 SaMask[1];   /* 64-bit mask */
} UserSigAction;

/* Kernel-side sigaction */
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

/* ============================================================================
 * Kernel API
 * ========================================================================== */
VOID  SignalInitTask(struct Task *T);
VOID  SignalFreeTask(struct Task *T);
INT   SignalSend(INT Pid, INT Sig, INT Code, UINT32 SenderPid);
INT   SignalSendToTask(struct Task *T, INT Sig, INT Code, UINT32 SenderPid);
BOOL  SignalHasPending(struct Task *T);
INT   SignalDeliver(struct Task *T, UINT64 *OutRsp, UINT64 *OutRip,
                    UINT64 *OutRdi, UINT64 *OutRsi, UINT64 *OutRdx);
VOID  SignalHandleChildExit(struct Task *Child, INT ExitCode);

/* Special handler values */
#define SIG_DFL  ((UINT64)0)
#define SIG_IGN  ((UINT64)1)