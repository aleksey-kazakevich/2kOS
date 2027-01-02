#include <Syscall/Internal.h>
#include <KObj/InputBuffer.h>
#include <Drivers/Power.h>
#include <Mem/Allocator.h>
#include <Drivers/Hpet.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Lib/StdIo.h>
#include <KObj/KObj.h>
#include <Clipboard.h>
#include <Io/StdIo.h>
#include <Basecon.h>
#include <Smp.h>

EXTERN(Timer, GTimer);

/* ============================================================================
 * reboot / umount2 / smp / ticks / stdio channels / kobj
 * ========================================================================== */

UINT64 SysRebootHandler(UINT64 Magic1, UINT64 Magic2, UINT64 Cmd,
                        UINT64 Arg, UINT64 Unused1, UINT64 Unused2) {
    (VOID)Arg; (VOID)Unused1; (VOID)Unused2;

    BOOL MagicOk = (Magic1 == 0x28121969 && Magic2 == 0x05121996) ||
                   (Magic1 == 0x05121996 && Magic2 == 0x16041998) ||
                   (Magic1 == 0x05121996 && Magic2 == 0x20112000) ||
                   (Magic1 == 0 && Magic2 == 0);
    if (!MagicOk) return SYSCALL_ERR(EINVAL);

    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    switch ((UINT32)Cmd) {
    case LINUX_RB_AUTOBOOT:     PowerReboot();   return 0;
    case LINUX_RB_POWER_OFF:    PowerShutdown(); return 0;
    case LINUX_RB_HALT_SYSTEM:  PowerHalt();     return 0;
    case LINUX_RB_KEXEC:
    case LINUX_RB_SW_SUSPEND:
    default:
        return SYSCALL_ERR(ENOSYS);
    }
}

UINT64 SysUmount2Handler(UINT64 TargetPtr, UINT64 Flags) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    if (Flags & ~UMOUNT_FLAGS_MASK) return SYSCALL_ERR(EINVAL);

    CHAR Target[PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)TargetPtr,
                                              Target, sizeof(Target));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    CHAR DriveName[DRIVE_NAME_MAX];
    UINT32 Len = 0;

    while (Target[Len] && Target[Len] != ':' && Len < DRIVE_NAME_MAX - 1) {
        DriveName[Len] = Target[Len];
        Len++;
    }
    DriveName[Len] = '\0';

    if (Len == 0) return SYSCALL_ERR(EINVAL);

    CHAR Probe[DRIVE_NAME_MAX + 4];
    SnPrintf(Probe, sizeof(Probe), "%s::/", DriveName);
    VfsInode *Tmp = NULLPTR;
    if (VfsWalk(VfsRootInode, Probe, &Tmp) != SUCCESS)
        return SYSCALL_ERR(EINVAL);
    VfsInodeUnref(Tmp);

    if (Cur->Cwd) {
        CHAR CwdPath[PATH_MAX];
        if (VfsBuildPath(Cur->Cwd, CwdPath, sizeof(CwdPath)) == SUCCESS) {
            if (StrStr(CwdPath, DriveName) != NULLPTR) {
                VfsInode *Root = VfsRootInode;
                VfsInodeRef(Root);
                VfsInodeUnref(Cur->Cwd);
                Cur->Cwd = Root;
            }
        }
    }

    INT Result = VfsUnmountDrive(DriveName);
    switch (Result) {
    case SUCCESS:    return 0;
    case NOT_FOUND:  return SYSCALL_ERR(ENOENT);
    case BUSY:       return SYSCALL_ERR(EBUSY);
    case NO_OBJECT:  return SYSCALL_ERR(EINVAL);
    default:         return SYSCALL_ERR(EIO);
    }
}

UINT64 Sys2KosSmpCountHandler(VOID) {
    return (UINT64)SmpGetCpuCount();
}

UINT64 Sys2KosSmpInfoHandler(UINT64 Index, UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!Cur->PageTable)      return SYSCALL_ERR(EFAULT);
    if (Size < sizeof(SmpCpuInfo)) return SYSCALL_ERR(EINVAL);
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if ((UINT64)BufPtr + Size < (UINT64)BufPtr) return SYSCALL_ERR(EFAULT);
    if ((UINT64)BufPtr + Size > 0x00007FFFFFFFFFFFULL) return SYSCALL_ERR(EFAULT);

    SmpCpuInfo Info;
    INT Rc = SmpGetCpuInfo((UINT32)Index, &Info);
    if (Rc != SUCCESS) {
        if (Rc == NOT_FOUND) return SYSCALL_ERR(ENOENT);
        return SYSCALL_ERR(EINVAL);
    }

    if (SyscallCopyToUser((VOID *)BufPtr, &Info, sizeof(Info)) != 0)
        return SYSCALL_ERR(EFAULT);

    return sizeof(Info);
}

UINT64 Sys2KosGetTicksHandler(VOID) {
    if (HpetIsAvailable()) {
        UINT64 Freq = HpetGetFrequency();
        UINT64 Counter = HpetReadCounter();
        if (Freq == 0) return 0;
        return (Counter * 1000000ULL) / Freq;
    }
    UINT64 Hz = GTimer.TickHz ? GTimer.TickHz : 1000ULL;
    return (GTimer.SchedTicks * 1000000ULL) / Hz;
}

/* ---- channel I/O ---- */

STATIC UINT64 SysWriteChannelCommon(StdIoChannel Ch, UINT64 BufPtr, UINT64 Size) {
    if (Size == 0) return 0;
    if (Size > 65536) Size = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Size);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    if (SyscallCopyFromUser(KernelBuf, (CONST VOID *)BufPtr, Size) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }

    INT W = StdIoWriteChannel(Ch, KernelBuf, (UINT32)Size);
    MemoryFree(KernelBuf);
    if (W < 0) return SYSCALL_ERR(EIO);
    return (UINT64)W;
}

UINT64 Sys2KosStdoutWriteHandler(UINT64 BufPtr, UINT64 Size) {
    return SysWriteChannelCommon(STDIO_CHAN_STDOUT, BufPtr, Size);
}
UINT64 Sys2KosStderrWriteHandler(UINT64 BufPtr, UINT64 Size) {
    return SysWriteChannelCommon(STDIO_CHAN_STDERR, BufPtr, Size);
}
UINT64 Sys2KosStdwarnWriteHandler(UINT64 BufPtr, UINT64 Size) {
    return SysWriteChannelCommon(STDIO_CHAN_STDWARN, BufPtr, Size);
}

UINT64 Sys2KosStdinReadHandler(UINT64 BufPtr, UINT64 Size) {
    if (Size == 0) return 0;
    if (Size > 65536) Size = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Size);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    UINT32 Got = 0;
    INT Rc = StdIoReadChannel(STDIO_CHAN_STDIN, KernelBuf, (UINT32)Size, &Got);
    if (Rc != SUCCESS) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EIO);
    }
    if (Got > 0 && SyscallCopyToUser((VOID *)BufPtr, KernelBuf, Got) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }
    MemoryFree(KernelBuf);
    return (UINT64)Got;
}

/* ---- KObj ---- */

UINT64 Sys2KosKObjOpenHandler(UINT64 PathPtr, UINT64 Access) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(ESRCH);

    if (Access == 0 || (Access & ~3ULL) != 0) return SYSCALL_ERR(EINVAL);

    CHAR Path[KOBJ_PATH_MAX];
    INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)PathPtr,
                                              Path, sizeof(Path));
    if (Rc != 0) return SYSCALL_ERR((UINT64)(-Rc));

    KObj *Obj = KObjFindByPath(Path);
    if (!Obj) return SYSCALL_ERR(ENOENT);

    if ((Obj->Access & (UINT32)Access) != (UINT32)Access) {
        KObjUnref(Obj);
        return SYSCALL_ERR(EACCES);
    }

    INT H = KObjHandleInstall(Obj, (UINT32)Access);
    if (H < 0) {
        KObjUnref(Obj);
        return SYSCALL_ERR(EMFILE);
    }

    return (UINT64)H;
}

UINT64 Sys2KosKObjCloseHandler(UINT64 Handle) {
    if (Handle >= KOBJ_HANDLE_MAX) return SYSCALL_ERR(EBADF);
    return KObjHandleClose((UINT32)Handle) == 0 ? 0 : SYSCALL_ERR(EBADF);
}

UINT64 Sys2KosKObjReadHandler(UINT64 Handle, UINT64 BufPtr, UINT64 Size) {
    if (Handle >= KOBJ_HANDLE_MAX) return SYSCALL_ERR(EBADF);
    if (Size == 0) return 0;
    if (Size > 65536) Size = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);

    KObj *Obj = KObjHandleGet((UINT32)Handle, KOBJ_ACCESS_READ);
    if (!Obj) return SYSCALL_ERR(EBADF);
    if (!Obj->Ops || !Obj->Ops->Read) return SYSCALL_ERR(EINVAL);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Size);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    UINT32 Got = 0;
    INT Rc = Obj->Ops->Read(Obj, 0, KernelBuf, (UINT32)Size, &Got);
    if (Rc != SUCCESS) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EIO);
    }

    if (Got > 0 && SyscallCopyToUser((VOID *)BufPtr, KernelBuf, Got) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }
    MemoryFree(KernelBuf);
    return (UINT64)Got;
}

UINT64 Sys2KosKObjWriteHandler(UINT64 Handle, UINT64 BufPtr, UINT64 Size) {
    if (Handle >= KOBJ_HANDLE_MAX) return SYSCALL_ERR(EBADF);
    if (Size == 0) return 0;
    if (Size > 65536) Size = 65536;
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);

    KObj *Obj = KObjHandleGet((UINT32)Handle, KOBJ_ACCESS_WRITE);
    if (!Obj) return SYSCALL_ERR(EBADF);
    if (!Obj->Ops || !Obj->Ops->Write) return SYSCALL_ERR(EINVAL);

    UINT8 *KernelBuf = (UINT8 *)MemoryAllocate(Size);
    if (!KernelBuf) return SYSCALL_ERR(ENOMEM);

    if (SyscallCopyFromUser(KernelBuf, (CONST VOID *)BufPtr, Size) != 0) {
        MemoryFree(KernelBuf);
        return SYSCALL_ERR(EFAULT);
    }

    UINT32 Written = 0;
    INT Rc = Obj->Ops->Write(Obj, 0, KernelBuf, (UINT32)Size, &Written);
    MemoryFree(KernelBuf);
    if (Rc != SUCCESS) return SYSCALL_ERR(EIO);
    return (UINT64)Written;
}

UINT64 Sys2KosBaseconShutdownHandler(VOID) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (Cur->Euid != 0) return SYSCALL_ERR(EPERM);
    BaseconShutdown(TRUE);
    return 0;
}

UINT64 Sys2KosClipboardSetHandler(UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if (Size == 0) { ClipboardClear(); return 0; }
    if (Size > CLIPBOARD_MAX_SIZE) Size = CLIPBOARD_MAX_SIZE;
    CHAR *Buf = (CHAR *)MemoryAllocate(Size + 1);
    if (!Buf) return SYSCALL_ERR(ENOMEM);
    if (SyscallCopyFromUser(Buf, (CONST VOID *)BufPtr, Size) != 0) {
        MemoryFree(Buf);
        return SYSCALL_ERR(EFAULT);
    }
    Buf[Size] = '\0';
    ClipboardSet(Buf, (UINT32)Size);
    MemoryFree(Buf);
    return 0;
}

UINT64 Sys2KosClipboardGetHandler(UINT64 BufPtr, UINT64 Size) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    if (!IsUserPointer((VOID *)BufPtr)) return SYSCALL_ERR(EFAULT);
    if (Size == 0) return 0;
    if (Size > CLIPBOARD_MAX_SIZE) Size = CLIPBOARD_MAX_SIZE;
    CHAR *Buf = (CHAR *)MemoryAllocate(Size);
    if (!Buf) return SYSCALL_ERR(ENOMEM);
    UINT32 Got = ClipboardGet(Buf, (UINT32)Size);
    if (Got > 0) {
        if (SyscallCopyToUser((VOID *)BufPtr, Buf, Got) != 0) {
            MemoryFree(Buf);
            return SYSCALL_ERR(EFAULT);
        }
    }
    MemoryFree(Buf);
    return (UINT64)Got;
}

UINT64 Sys2kosInputSubscribeHandler(UINT64 DeviceMask, UINT64 Flags) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);
    INT Rc = InputSubscribe((UINT32)DeviceMask, (UINT32)Flags);
    if (Rc < 0) return SYSCALL_ERR((UINT64)(-Rc));
    return 0;
}

UINT64 Sys2kosInputUnsubscribeHandler(UINT64 Unused) {
    (VOID)Unused;
    Task *Cur = GetCurrentTask();
    if (!Cur) return SYSCALL_ERR(ESRCH);
    InputUnsubscribeAllForTask(Cur);
    return 0;
}