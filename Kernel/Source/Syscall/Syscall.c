#include <Syscall/Internal.h>
#include <Syscall/Syscall.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Io/StdOut.h>

SyscallFunction GSyscallTable[SYSCALL_MAX] = {0};
STATIC UINT32 GSyscallCount = 0;

INT SyscallRegister(UINT64 Num, SyscallFunction Func) {
    if (Num >= SYSCALL_MAX) return INCORRECT_VALUE;
    if (GSyscallTable[Num] != NULLPTR) return ALREADY_EXISTS;

    GSyscallTable[Num] = Func;
    GSyscallCount++;
    return SUCCESS;
}

/* Public wrapper used by kernel code (e.g. StdIo) to copy to a user
 * task's address space via the current task's page table. */
INT CopyToUser(VOID *Dest, CONST VOID *Src, USIZE Size) {
    return SyscallCopyToUser(Dest, Src, Size);
}

STATIC VOID SyscallRegisterAll(VOID) {
    /* File I/O */
    SyscallRegister(SYS_READ,       (SyscallFunction)SysReadHandler);
    SyscallRegister(SYS_WRITE,      (SyscallFunction)SysWriteHandler);
    SyscallRegister(SYS_OPEN,       (SyscallFunction)SysOpenHandler);
    SyscallRegister(SYS_OPENAT,     (SyscallFunction)SysOpenAtHandler);
    SyscallRegister(SYS_CLOSE,      (SyscallFunction)SysCloseHandler);
    SyscallRegister(SYS_LSEEK,      (SyscallFunction)SysLseekHandler);
    SyscallRegister(SYS_STAT,       (SyscallFunction)SysStatHandler);
    SyscallRegister(SYS_FSTAT,      (SyscallFunction)SysFstatHandler);
    SyscallRegister(SYS_NEWFSTATAT, (SyscallFunction)SysNewFstatAtHandler);
    SyscallRegister(SYS_GETDENTS64, (SyscallFunction)SysGetdents64Handler);
	SyscallRegister(SYS_FCNTL, (SyscallFunction)SysFcntlHandler);
	SyscallRegister(SYS_POLL, (SyscallFunction)SysPollHandler);
	SyscallRegister(SYS_EPOLL_CREATE, (SyscallFunction)SysEpollCreateHandler);
	SyscallRegister(SYS_EPOLL_CTL, (SyscallFunction)SysEpollCtlHandler);
	SyscallRegister(SYS_EPOLL_WAIT, (SyscallFunction)SysEpollWaitHandler);
    SyscallRegister(SYS_FTRUNCATE, (SyscallFunction)SysFtruncateHandler);

    /* Directory */
    SyscallRegister(SYS_GETCWD,  (SyscallFunction)SysGetcwdHandler);
    SyscallRegister(SYS_CHDIR,   (SyscallFunction)SysChdirHandler);
    SyscallRegister(SYS_FCHDIR,  (SyscallFunction)SysFchdirHandler);
    SyscallRegister(SYS_MKDIR,   (SyscallFunction)SysMkdirHandler);
    SyscallRegister(SYS_MKDIRAT, (SyscallFunction)SysMkdirAtHandler);
    SyscallRegister(SYS_RMDIR,   (SyscallFunction)SysRmdirHandler);
    SyscallRegister(SYS_UNLINK,  (SyscallFunction)SysUnlinkHandler);
    SyscallRegister(SYS_UNLINKAT,(SyscallFunction)SysUnlinkAtHandler);
    SyscallRegister(SYS_FTRUNCATE, (SyscallFunction)SysFtruncateHandler);

    /* Memory */
    SyscallRegister(SYS_BRK,    (SyscallFunction)SysBrkHandler);
    SyscallRegister(SYS_MMAP,   (SyscallFunction)SysMmapHandler);
    SyscallRegister(SYS_MUNMAP, (SyscallFunction)SysMunmapHandler);
    SyscallRegister(SYS_MPROTECT, (SyscallFunction)SysMprotectHandler);
	SyscallRegister(SYS_SHMGET, (SyscallFunction)SysShmGetHandler);
	SyscallRegister(SYS_SHMAT,  (SyscallFunction)SysShmAtHandler);
	SyscallRegister(SYS_SHMDT,  (SyscallFunction)SysShmDtHandler);
	SyscallRegister(SYS_SHMCTL, (SyscallFunction)SysShmCtlHandler);

    /* Pipe */
    SyscallRegister(SYS_PIPE,  (SyscallFunction)SysPipeHandler);
    SyscallRegister(SYS_PIPE2, (SyscallFunction)SysPipe2Handler);

    /* Process */
    SyscallRegister(SYS_EXIT,       (SyscallFunction)SysExitHandler);
    SyscallRegister(SYS_GETPID,     (SyscallFunction)SysGetPidHandler);
    SyscallRegister(SYS_GETPPID,    (SyscallFunction)SysGetPpidHandler);
    SyscallRegister(SYS_SETPGID,    (SyscallFunction)SysSetPgidHandler);
    SyscallRegister(SYS_GETGROUPS,  (SyscallFunction)SysGetGroupsHandler);
    SyscallRegister(SYS_SETGROUPS,  (SyscallFunction)SysSetGroupsHandler);
    SyscallRegister(SYS_FORK,           (SyscallFunction)SysForkHandler);
    SyscallRegister(SYS_CLONE,          (SyscallFunction)SysCloneHandler);
    SyscallRegister(SYS_WAIT4,          (SyscallFunction)SysWait4Handler);
    SyscallRegister(SYS_EXIT_GROUP,     (SyscallFunction)SysExitGroupHandler);
    SyscallRegister(SYS_ARCH_PRCTL,     (SyscallFunction)SysArchPrctlHandler);
    SyscallRegister(SYS_SET_TID_ADDR,   (SyscallFunction)SysSetTidAddrHandler);
    SyscallRegister(SYS_FUTEX,          (SyscallFunction)SysFutexHandler);
    SyscallRegister(SYS_EXECVE,     (SyscallFunction)SysExecveHandler);
    SyscallRegister(SYS_RT_SIGACTION,  (SyscallFunction)SysRtSigactionHandler);
    SyscallRegister(SYS_RT_SIGPROCMASK,(SyscallFunction)SysRtSigprocmaskHandler);
    SyscallRegister(SYS_RT_SIGRETURN,  (SyscallFunction)SysRtSigreturnHandler);
    SyscallRegister(SYS_RT_SIGPENDING, (SyscallFunction)SysRtSigpendingHandler);
    SyscallRegister(SYS_KILL,          (SyscallFunction)SysKillHandler);
    SyscallRegister(SYS_PAUSE, (SyscallFunction)SysPauseHandler);

    /* Credentials */
    SyscallRegister(SYS_GETUID,  (SyscallFunction)SysGetUidHandler);
    SyscallRegister(SYS_GETEUID, (SyscallFunction)SysGetEuidHandler);
    SyscallRegister(SYS_GETGID,  (SyscallFunction)SysGetGidHandler);
    SyscallRegister(SYS_GETEGID, (SyscallFunction)SysGetEgidHandler);
    SyscallRegister(SYS_SETUID,  (SyscallFunction)SysSetUidHandler);
    SyscallRegister(SYS_SETGID,  (SyscallFunction)SysSetGidHandler);

    SyscallRegister(SYS_2KOS_GETPWUID,      (SyscallFunction)Sys2KosGetPwUidHandler);
    SyscallRegister(SYS_2KOS_GETPWNAM,      (SyscallFunction)Sys2KosGetPwNamHandler);
    SyscallRegister(SYS_2KOS_CHECKPASS,     (SyscallFunction)Sys2KosCheckPassHandler);
    SyscallRegister(SYS_2KOS_GETCURRENTUID, (SyscallFunction)Sys2KosGetCurrentUidHandler);
    SyscallRegister(SYS_2KOS_GETCURRENTGID, (SyscallFunction)Sys2KosGetCurrentGidHandler);
    SyscallRegister(SYS_2KOS_SETCURRENTUID, (SyscallFunction)Sys2KosSetCurrentUidHandler);
    SyscallRegister(SYS_2KOS_SETCURRENTGID, (SyscallFunction)Sys2KosSetCurrentGidHandler);

    /* Misc */
    SyscallRegister(SYS_REBOOT,   (SyscallFunction)SysRebootHandler);
    SyscallRegister(SYS_UMOUNT2,  (SyscallFunction)SysUmount2Handler);
    SyscallRegister(SYS_2KOS_SMPCOUNT, (SyscallFunction)Sys2KosSmpCountHandler);
    SyscallRegister(SYS_2KOS_SMPINFO,  (SyscallFunction)Sys2KosSmpInfoHandler);
    SyscallRegister(SYS_2KOS_GETTICKS, (SyscallFunction)Sys2KosGetTicksHandler);

    SyscallRegister(SYS_2KOS_STDOUT_WRITE, (SyscallFunction)Sys2KosStdoutWriteHandler);
    SyscallRegister(SYS_2KOS_STDERR_WRITE, (SyscallFunction)Sys2KosStderrWriteHandler);
    SyscallRegister(SYS_2KOS_STDWARN_WRITE,(SyscallFunction)Sys2KosStdwarnWriteHandler);
    SyscallRegister(SYS_2KOS_STDIN_READ,   (SyscallFunction)Sys2KosStdinReadHandler);
    SyscallRegister(SYS_2KOS_BASECON_SHUTDOWN,
                (SyscallFunction)Sys2KosBaseconShutdownHandler);
    SyscallRegister(SYS_2KOS_KOBJ_OPEN,  (SyscallFunction)Sys2KosKObjOpenHandler);
    SyscallRegister(SYS_2KOS_KOBJ_CLOSE, (SyscallFunction)Sys2KosKObjCloseHandler);
    SyscallRegister(SYS_2KOS_KOBJ_READ,  (SyscallFunction)Sys2KosKObjReadHandler);
    SyscallRegister(SYS_2KOS_KOBJ_WRITE, (SyscallFunction)Sys2KosKObjWriteHandler);

    SyscallRegister(SYS_2KOS_CLIPBOARD_SET, (SyscallFunction)Sys2KosClipboardSetHandler);
    SyscallRegister(SYS_2KOS_CLIPBOARD_GET, (SyscallFunction)Sys2KosClipboardGetHandler);

    SyscallRegister(SYS_2KOS_MEMINFO,    (SyscallFunction)Sys2KosMemInfoHandler);
    SyscallRegister(SYS_2KOS_SMBIOS_MEM, (SyscallFunction)Sys2KosSmbiosMemHandler);

    SyscallRegister(SYS_2KOS_GDL, (SyscallFunction)Sys2KosGdlHandler);

	SyscallRegister(SYS_2KOS_INPUT_SUBSCRIBE,   (SyscallFunction)Sys2kosInputSubscribeHandler);
	SyscallRegister(SYS_2KOS_INPUT_UNSUBSCRIBE, (SyscallFunction)Sys2kosInputUnsubscribeHandler);

	SyscallRegister(SYS_SOCKET,     (SyscallFunction)SysSocketHandler);
	SyscallRegister(SYS_SOCKETPAIR, (SyscallFunction)SysSocketpairHandler);
	SyscallRegister(SYS_SENDTO,     (SyscallFunction)SysSendHandler);
	SyscallRegister(SYS_RECVFROM,   (SyscallFunction)SysRecvHandler);
	SyscallRegister(SYS_BIND,    (SyscallFunction)SysBindHandler);
	SyscallRegister(SYS_LISTEN,  (SyscallFunction)SysListenHandler);
	SyscallRegister(SYS_CONNECT, (SyscallFunction)SysConnectHandler);
	SyscallRegister(SYS_ACCEPT,  (SyscallFunction)SysAcceptHandler);
    SyscallRegister(SYS_GETSOCKNAME, (SyscallFunction)SysGetsocknameHandler);

    StdOutPrintf("syscall: %d handlers registered\n", GSyscallCount);
}

VOID SyscallInit(VOID) {
    StdOutPrintf("syscall: initializing...\n");

    for (UINT64 I = 0; I < SYSCALL_MAX; I++) {
        GSyscallTable[I] = NULLPTR;
    }
    GSyscallCount = 0;

    SyscallRegisterAll();

    StdOutPrintf("syscall: initialization complete\n");
}

UINT64 SyscallHandler(UINT64 Num, UINT64 Arg1, UINT64 Arg2, UINT64 Arg3,
                      UINT64 Arg4, UINT64 Arg5, UINT64 Arg6) {
    if (Num >= SYSCALL_MAX) return SYSCALL_ERR(ENOSYS);

    SyscallFunction Func = GSyscallTable[Num];
    if (!Func) return SYSCALL_ERR(ENOSYS);

    return Func(Arg1, Arg2, Arg3, Arg4, Arg5, Arg6);
}
