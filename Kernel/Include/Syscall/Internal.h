#pragma once

#include <Drivers/Smbios.h>
#include <Mem/PhysAlloc.h>
#include <Linux/Fcntl.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Scheduler.h>
#include <Fs/Vfs.h>
#include <Return.h>
#include <Types.h>
#include <Errno.h>

/* ============================================================================
 * Shared constants
 * ========================================================================== */

#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4
#define PROT_SEM        0x8        /* accepted, ignored (futex-related) */
#define PROT_GROWSDOWN  0x01000000 /* mprotect: extend to stack bottom */
#define PROT_GROWSUP    0x02000000 /* mprotect: extend to stack top    */

#define MAP_SHARED          0x01
#define MAP_PRIVATE         0x02
#define MAP_SHARED_VALIDATE 0x03
#define MAP_TYPE            0x0f     /* mask for shared/private/validate */
#define MAP_FIXED           0x10
#define MAP_ANONYMOUS       0x20
#define MAP_ANON            MAP_ANONYMOUS

/* Linux-specific flags. We accept (and mostly ignore) the ones that
 * user-space routinely passes; we reject the ones that require
 * kernel features we don't have. */
#define MAP_GROWSDOWN       0x00100   /* stack-like; accepted, ignored */
#define MAP_DENYWRITE       0x00800   /* deprecated since Linux 2.4; ignored */
#define MAP_EXECUTABLE      0x01000   /* deprecated since Linux 2.4; ignored */
#define MAP_LOCKED          0x02000   /* mlock() semantics; accepted, ignored */
#define MAP_NORESERVE       0x04000   /* no swap reservation; ignored */
#define MAP_POPULATE        0x08000   /* pre-fault pages; IMPLEMENTED */
#define MAP_NONBLOCK        0x10000   /* only with POPULATE; ignored */
#define MAP_STACK           0x20000   /* stack hint; accepted, ignored */
#define MAP_HUGETLB         0x40000   /* huge pages; REJECTED (EINVAL) */
#define MAP_SYNC            0x80000   /* DAX sync; REJECTED (EOPNOTSUPP) */
#define MAP_FIXED_NOREPLACE 0x100000  /* IMPLEMENTED */
#define MAP_EXCL            0x00400   /* with FIXED; IMPLEMENTED */
#define MAP_UNINITIALIZED   0x4000000 /* embedded; accepted, we always zero */

#define USER_MMAP_START   0x0000000010000000ULL
#define USER_MMAP_MAX     0x00007F000000000000ULL

#define MAP_HUGE_SHIFT      26
#define MAP_HUGE_MASK       0x3f

/* madvise hints (for future madvise(2) implementation) */
#define MADV_NORMAL         0
#define MADV_RANDOM         1
#define MADV_SEQUENTIAL     2
#define MADV_WILLNEED       3
#define MADV_DONTNEED       4
#define MADV_FREE           8
#define MADV_REMOVE         9
#define MADV_DONTFORK       10
#define MADV_DOFORK         11
#define MADV_MERGEABLE      12
#define MADV_UNMERGEABLE    13
#define MADV_HUGEPAGE       14
#define MADV_NOHUGEPAGE     15
#define MADV_DONTDUMP       16
#define MADV_DODUMP         17
#define MADV_WIPEONFORK     18
#define MADV_KEEPONFORK     19

#define MREMAP_MAYMOVE      1
#define MREMAP_FIXED        2
#define MREMAP_DONTUNMAP    4

#define MAP_ACCEPTED_FLAGS \
    (MAP_TYPE | MAP_FIXED | MAP_ANONYMOUS | MAP_GROWSDOWN | \
     MAP_DENYWRITE | MAP_EXECUTABLE | MAP_LOCKED | MAP_NORESERVE | \
     MAP_POPULATE | MAP_NONBLOCK | MAP_STACK | MAP_HUGETLB | \
     MAP_SYNC | MAP_FIXED_NOREPLACE | MAP_EXCL | MAP_UNINITIALIZED)

#define LINUX_RB_AUTOBOOT      0x01234567
#define LINUX_RB_HALT_SYSTEM   0xCdef0123
#define LINUX_RB_POWER_OFF     0x4321fedc
#define LINUX_RB_KEXEC         0x45584543
#define LINUX_RB_SW_SUSPEND    0xd000fce2

#define MNT_FORCE       0x00000001
#define MNT_DETACH      0x00000002
#define MNT_EXPIRE      0x00000004
#define UMOUNT_NOFOLLOW 0x00000008
#define UMOUNT_FLAGS_MASK (MNT_FORCE | MNT_DETACH | MNT_EXPIRE | UMOUNT_NOFOLLOW)

#define MAP_FAILED   ((UINT64)-1)

#define WNOHANG 1

/* ============================================================================
 * Linux-compatible system call numbers (x86_64).
 *
 * Only the base ABI subset is implemented. Numbers match
 * arch/x86/entry/syscalls/syscall_64.tbl so that unmodified
 * Linux binaries (musl, glibc, busybox) can call into the kernel.
 * ========================================================================== */

#define SYS_READ           0    /* read(fd, buf, count)         */
#define SYS_WRITE          1    /* write(fd, buf, count)        */
#define SYS_OPEN           2    /* open(path, flags, mode)      */
#define SYS_CLOSE          3    /* close(fd)                    */
#define SYS_STAT           4    /* stat(path, statbuf)          */
#define SYS_FSTAT          5    /* fstat(fd, statbuf)           */
#define SYS_POLL           7
#define SYS_LSEEK          8    /* lseek(fd, offset, whence)    */
#define SYS_MMAP           9    /* mmap(addr, len, prot, flags, fd, off) */
#define SYS_MPROTECT      10    /* mprotect(addr, len, prot) */
#define SYS_MUNMAP        11    /* munmap(addr, len)            */
#define SYS_BRK           12    /* brk(addr)                    */
#define SYS_RT_SIGACTION   13
#define SYS_RT_SIGPROCMASK 14
#define SYS_RT_SIGRETURN   15
#define SYS_KILL           62
#define SYS_PIPE          22    /* pipe(int pipefd[2])          */
#define SYS_SHMGET        29
#define SYS_SHMAT         30
#define SYS_SHMCTL        31
#define SYS_PAUSE         34
#define SYS_GETPID        39    /* getpid()                     */
#define SYS_SOCKET        41
#define SYS_CONNECT		  42
#define SYS_ACCEPT 		  43
#define SYS_SENDTO        44
#define SYS_RECVFROM      45
#define SYS_BIND 		  49
#define SYS_LISTEN        50
#define SYS_GETSOCKNAME   51
#define SYS_SOCKETPAIR    53
#define SYS_CLONE         56
#define SYS_FORK          57
#define SYS_EXECVE        59
#define SYS_EXIT          60    /* exit(code)                   */
#define SYS_WAIT4         61
#define SYS_SHMDT         67
#define SYS_FCNTL         72
#define SYS_FTRUNCATE     77
#define SYS_GETCWD        79    /* getcwd(buf, size)            */
#define SYS_CHDIR         80    /* chdir(path)                  */
#define SYS_FCHDIR        81    /* fchdir(fd)                   */
#define SYS_MKDIR         83    /* mkdir(path, mode)            */
#define SYS_RMDIR         84    /* rmdir(path)                  */
#define SYS_UNLINK        87    /* unlink(path)                 */
#define SYS_GETUID       102    /* getuid()                     */
#define SYS_GETGID       104    /* getgid()                     */
#define SYS_SETUID       105    /* setuid(uid)                  */
#define SYS_SETGID       106    /* setgid(gid)                  */
#define SYS_GETEUID      107    /* geteuid()                    */
#define SYS_GETEGID      108    /* getegid()                    */
#define SYS_SETPGID      109    /* setpgid(pid, pgid)           */
#define SYS_GETPPID      110    /* getppid()                    */
#define SYS_GETGROUPS    115    /* getgroups(size, list)        */
#define SYS_SETGROUPS    116    /* setgroups(size, list)        */
#define SYS_RT_SIGPENDING 127
#define SYS_ARCH_PRCTL   158
#define SYS_UMOUNT2      166    /* umount2(target, flags)       */
#define SYS_REBOOT       169    /* reboot(magic1, magic2, cmd, arg) */
#define SYS_FUTEX        202
#define SYS_EPOLL_CREATE 213
#define SYS_GETDENTS64   217    /* getdents64(fd, dirp, count)  */
#define SYS_SET_TID_ADDR 218
#define SYS_EXIT_GROUP   231
#define SYS_EPOLL_WAIT   232
#define SYS_EPOLL_CTL    233
#define SYS_OPENAT       257    /* openat(dirfd, path, flags, mode) */
#define SYS_MKDIRAT      258    /* mkdirat(dirfd, path, mode)   */
#define SYS_NEWFSTATAT   262    /* newfstatat(dirfd, path, buf, flags) */
#define SYS_UNLINKAT     263    /* unlinkat(dirfd, path, flags) */
#define SYS_PIPE2        293    /* pipe2(int pipefd[2], int flags) */

/* ============================================================================
 * 2KOS-specific extensions.
 *
 * Range 1100+ is used to avoid any collision with Linux and the x32 ABI.
 * These are NOT Linux-compatible and must not be called by Linux binaries.
 * ========================================================================== */

#define SYS_2KOS_KOBJ_OPEN     1100
#define SYS_2KOS_KOBJ_CLOSE    1101
#define SYS_2KOS_KOBJ_READ     1102
#define SYS_2KOS_KOBJ_WRITE    1103
#define SYS_2KOS_STDOUT_WRITE  1110
#define SYS_2KOS_STDERR_WRITE  1111
#define SYS_2KOS_STDWARN_WRITE 1112
#define SYS_2KOS_STDIN_READ    1113
#define SYS_2KOS_GETTICKS      1120
#define SYS_2KOS_SMPCOUNT      1123
#define SYS_2KOS_SMPINFO       1124
#define SYS_2KOS_MEMINFO       1125
#define SYS_2KOS_SMBIOS_MEM    1126
#define SYS_2KOS_INPUT_SUBSCRIBE 1127
#define SYS_2KOS_INPUT_UNSUBSCRIBE 1128
#define SYS_2KOS_GETPWUID      1130
#define SYS_2KOS_GETPWNAM      1131
#define SYS_2KOS_CHECKPASS     1132
#define SYS_2KOS_GETCURRENTUID 1133
#define SYS_2KOS_GETCURRENTGID 1134
#define SYS_2KOS_SETCURRENTUID 1135
#define SYS_2KOS_SETCURRENTGID 1136
#define SYS_2KOS_GDL           1140
#define SYS_2KOS_BASECON_SHUTDOWN 1142
#define SYS_2KOS_CLIPBOARD_SET 1160
#define SYS_2KOS_CLIPBOARD_GET 1161


#define SYSCALL_MAX            2048


/* GDL sub-commands (first argument to SYS_2KOS_GDL) */
#define GDL_CMD_GET_INFO       0   /* A1 = ptr to u32[2] (w, h)              */
#define GDL_CMD_FILL_RECT      1   /* A1=x A2=y A3=w A4=h A5=argb            */
#define GDL_CMD_DRAW_RECT      2   /* same as FILL_RECT, outline only        */
#define GDL_CMD_DRAW_STRING    3   /* A1=x A2=y A3=fg A4=bg A5=user str ptr  */
#define GDL_CMD_PUT_PIXEL      4   /* A1=x A2=y A3=argb                      */
#define GDL_CMD_CLEAR          5   /* A1=argb                                */
#define GDL_CMD_PRESENT        6   /* A1=full_redraw (bool)                  */
#define GDL_CMD_DRAW_LINE      7   /* A1=x0 A2=y0 A3=x1 A4=y1 A5=argb        */
#define GDL_CMD_FILL_CIRCLE    8   /* A1=cx A2=cy A3=radius A4=argb          */
#define GDL_CMD_DRAW_CIRCLE    9   /* A1=cx A2=cy A3=radius A4=argb          */
#define GDL_CMD_BLIT           10  /* A1=x A2=y A3=w A4=h A5=user bitmap ptr */
#define GDL_CMD_CREATE_LAYER    20
#define GDL_CMD_DESTROY_LAYER   21
#define GDL_CMD_SET_LAYER_POS   22
#define GDL_CMD_SET_LAYER_VIS   23
#define GDL_CMD_SET_LAYER_SIZE  24
#define GDL_CMD_LAYER_FILL      25
#define GDL_CMD_LAYER_BLIT      26
#define GDL_CMD_LAYER_TEXT      27
#define GDL_CMD_LAYER_RECT      28
#define GDL_CMD_LAYER_PRESENT   29
#define GDL_CMD_LAYER_FILL_RECT   30   /* A1=layer, A2=(y<<16)|x, A3=(h<<16)|w, A4=argb */
#define GDL_CMD_LAYER_DRAW_STRING 31   /* A1=layer, A2=(y<<16)|x, A3=fg, A4=bg, A5=str */
#define GDL_CMD_LAYER_DRAW_LINE   32   /* A1=layer, A2=(y0<<16)|x0, A3=(y1<<16)|x1, A4=argb */

/* ============================================================================
* Memory info structures
* ========================================================================== */
typedef struct {
    UINT64 TotalPhysical;
    UINT64 UsedPhysical;
    UINT64 FreePhysical;
    UINT64 TotalHeap;
    UINT64 UsedHeap;
    UINT64 FreeHeap;
    UINT64 LargestFreeBlock;
    UINT32 HeapBlocks;
    UINT32 HeapUsed;
    UINT32 HeapFree;
    UINT32 PageCachePages;
    UINT32 PageCacheDirty;
    UINT32 PageCacheMax;
    UINT64 PageCacheHits;
    UINT64 PageCacheMisses;
    UINT64 PageCacheEvicts;
    UINT64 PageCacheWritebacks;
} MemInfo;

/* ============================================================================
 * struct linux_dirent64 — Linux layout.
 * ========================================================================== */

typedef struct {
    UINT64 d_ino;
    INT64  d_off;
    UINT16 d_reclen;
    UINT8  d_type;
    CHAR   d_name[];
} ATTRIBUTE(packed) LinuxDirent64;

/* ============================================================================
 * struct stat — Linux x86_64 layout. 144 bytes.
 * ========================================================================== */

typedef struct {
    UINT64 st_dev;
    UINT64 st_ino;
    UINT64 st_nlink;
    UINT32 st_mode;
    UINT32 st_uid;
    UINT32 st_gid;
    UINT32 __pad0;
    UINT64 st_rdev;
    INT64  st_size;
    INT64  st_blksize;
    INT64  st_blocks;
    INT64  st_atime;
    INT64  st_atime_nsec;
    INT64  st_mtime;
    INT64  st_mtime_nsec;
    INT64  st_ctime;
    INT64  st_ctime_nsec;
    INT64  __unused[3];
} ATTRIBUTE(packed) LinuxStat64;

typedef UINT64 (*SyscallFunction)(UINT64 Arg1, UINT64 Arg2, UINT64 Arg3,
                                  UINT64 Arg4, UINT64 Arg5, UINT64 Arg6);

_Static_assert(sizeof(LinuxStat64) == 144,
               "LinuxStat64 must be exactly 144 bytes (Linux x86_64 ABI)");
_Static_assert(sizeof(LinuxDirent64) == 19,
               "LinuxDirent64 header must be 19 bytes (d_name is flexible)");

typedef struct {
    INT   fd;
    INT16 events;
    INT16 revents;
} PollFd;

typedef union EpollData {
    VOID    *ptr;
    INT      fd;
    UINT32   u32;
    UINT64   u64;
} EpollData;

typedef struct {
    UINT32   events;
    EpollData data;
} __attribute__((packed)) EpollEvent;

typedef struct EpollCtx EpollCtx;
typedef struct EpollItem {
    INT           Fd;
    UINT32        Events;
    EpollData     Data;
    struct EpollItem *Next;
} EpollItem;

struct EpollCtx {
    EpollItem    *Items;
    UINT32        ItemCount;
    SpinLock      Lock;
    ListHead      Waiters;
};

/* ============================================================================
 * Shared helpers
 * ========================================================================== */

/* User address lives below the kernel half and above the code base. */
STATIC INLINE BOOL IsUserPointer(VOID *Ptr) {
    UINT64 Addr = (UINT64)Ptr;
    return (Addr >= USER_CODE_VADDR && Addr < 0x00007FFFFFFFFFFFULL);
}

/* Convert user ptr to kernel. Returns 0 on success, negative errno on failure. */
STATIC INLINE INT SyscallCopyFromUser(VOID *Dest, CONST VOID *Src, USIZE Size) {
    Task *Current = GetCurrentTask();
    if (!Current || !Current->PageTable) return -EINVAL;
    if (!Dest || !Src || Size == 0)      return -EINVAL;

    INT Rc = PagingCopyFromUser(Current->PageTable, Dest, (UINT64)Src, Size);
    switch (Rc) {
    case SUCCESS:           return 0;
    case NO_OBJECT:         return -EFAULT;
    case PERMISSION_DENIED: return -EFAULT;
    case INCORRECT_VALUE:   return -EFAULT;
    default:                return -EFAULT;
    }
}

/* Convert kernel ptr to user. Returns 0 on success, negative errno on failure. */
STATIC INLINE INT SyscallCopyToUser(VOID *Dest, CONST VOID *Src, USIZE Size) {
    Task *Current = GetCurrentTask();
    if (!Current || !Current->PageTable) return -EINVAL;
    if (!Dest || !Src || Size == 0)      return -EINVAL;

    INT Rc = PagingCopyToUser(Current->PageTable, (UINT64)Dest, Src, Size);
    switch (Rc) {
    case SUCCESS:           return 0;
    case NO_OBJECT:         return -EFAULT;
    case PERMISSION_DENIED: return -EFAULT;
    case INCORRECT_VALUE:   return -EFAULT;
    default:                return -EFAULT;
    }
}

/* Copy a user string, bounded. Returns 0 on success, negative errno on failure. */
STATIC INLINE INT SyscallCopyStringFromUserBounded(CONST CHAR *UserStr,
                                                    CHAR *KernelStr,
                                                    USIZE MaxLen) {
    if (!UserStr || !KernelStr || MaxLen == 0) return -EINVAL;
    if (!IsUserPointer((VOID *)UserStr))       return -EFAULT;

    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->PageTable) return -EINVAL;

    USIZE I = 0;
    while (I < MaxLen - 1) {
        UINT64 Addr = (UINT64)(UserStr + I);
        UINT64 Off  = Addr & (PAGE_SIZE - 1);
        USIZE  Chunk = PAGE_SIZE - Off;
        if (Chunk > MaxLen - 1 - I) Chunk = MaxLen - 1 - I;

        PagingLookupResult R = PagingLookupVirtEx(Cur->PageTable, Addr);
        if (!R.Present || !(R.Flags & PTE_USER)) return -EFAULT;

        CONST CHAR *Src = (CONST CHAR *)PhysToVirt(R.Phys);
        for (USIZE K = 0; K < Chunk; K++) {
            CHAR C = Src[K];
            KernelStr[I + K] = C;
            if (C == '\0') return 0;
        }
        I += Chunk;
    }
    KernelStr[MaxLen - 1] = '\0';
    return -ENAMETOOLONG;
}

/* Linux O_* → VFS_O_*. Returns 0 on success, -EINVAL on unknown access mode. */
STATIC INLINE INT LinuxToVfsOpenFlags(UINT32 LinuxFlags, UINT32 *OutVfsFlags) {
    UINT32 Access = LinuxFlags & O_ACCMODE;
    UINT32 Vfs = 0;

    switch (Access) {
    case O_RDONLY: Vfs = VFS_O_READ;                break;
    case O_WRONLY: Vfs = VFS_O_WRITE;               break;
    case O_RDWR:   Vfs = VFS_O_READ | VFS_O_WRITE;  break;
    default:       return -EINVAL;
    }

    if (LinuxFlags & O_CREAT)  Vfs |= VFS_O_CREAT;
    if (LinuxFlags & O_TRUNC)  Vfs |= VFS_O_TRUNC;
    if (LinuxFlags & O_APPEND) Vfs |= VFS_O_APPEND;
    if (LinuxFlags & O_EXCL)   Vfs |= VFS_O_EXCL;

    *OutVfsFlags = Vfs;
    return 0;
}

STATIC INLINE INT SyscallCopyPathToUser(CONST CHAR *KernelPath, CHAR *UserBuf, USIZE UserSize) {
    if (!KernelPath || !UserBuf || UserSize == 0) return -EINVAL;

    CONST CHAR *Sep = StrStr(KernelPath, "::");
    CONST CHAR *PosixPath = KernelPath;

    if (Sep) {
        PosixPath = Sep + 2;
    }

    if (PosixPath[0] == '\0') {
        PosixPath = "/";
    }

    USIZE PathLen = StrLen(PosixPath) + 1;
    if (PathLen > UserSize) {
        return -ERANGE;
    }

    INT Rc = SyscallCopyToUser(UserBuf, PosixPath, PathLen);
    return Rc;
}

/* Resolve the base directory for *at() syscalls. Returns a ref'd inode,
 * or NULLPTR on error. Caller must VfsInodeUnref. */
STATIC INLINE VfsInode *SyscallResolveDirBase(INT DirFd) {
    Task *Cur = GetCurrentTask();
    if (!Cur) return NULLPTR;

    if (DirFd == AT_FDCWD) {
        VfsInode *Base = Cur->Cwd ? Cur->Cwd : VfsCurrentDir;
        if (!Base) return NULLPTR;
        VfsInodeRef(Base);
        return Base;
    }

    FdEntry *E = FdGet(&Cur->Fds, (UINT32)DirFd);
    if (!E || E->Kind != FD_KIND_VFS) return NULLPTR;
    if (E->File->FInode->IMode != FT_DIR) return NULLPTR;

    VfsInodeRef(E->File->FInode);
    return E->File->FInode;
}

/* VFS stat → Linux stat. */
STATIC INLINE VOID VfsStatToLinux(VfsStats *In, LinuxStat64 *Out) {
    MemSet(Out, 0, sizeof(LinuxStat64));
    Out->st_dev     = 0;
    Out->st_ino     = In->StIno;
    Out->st_nlink   = In->StNlink;
    Out->st_mode    = In->StMode;
    Out->st_uid     = In->StUid;
    Out->st_gid     = In->StGid;
    Out->st_rdev    = 0;
    Out->st_size    = (INT64)In->StSize;
    Out->st_blksize = 4096;
    Out->st_blocks  = (INT64)((In->StSize + 511) / 512);
    Out->st_atime   = (INT64)In->StAtime;
    Out->st_mtime   = (INT64)In->StMtime;
    Out->st_ctime   = (INT64)In->StCtime;
}

/* ============================================================================
 * Handler prototypes
 * ========================================================================== */

/* File I/O */
UINT64 SysReadHandler        (UINT64 Fd, UINT64 BufPtr, UINT64 Count);
UINT64 SysWriteHandler       (UINT64 Fd, UINT64 BufPtr, UINT64 Count);
UINT64 SysOpenHandler        (UINT64 PathPtr, UINT64 Flags, UINT64 Mode);
UINT64 SysOpenAtHandler      (UINT64 DirFd, UINT64 PathPtr, UINT64 Flags, UINT64 Mode);
UINT64 SysCloseHandler       (UINT64 Fd);
UINT64 SysLseekHandler       (UINT64 Fd, UINT64 Offset, UINT64 Whence);
UINT64 SysStatHandler        (UINT64 PathPtr, UINT64 StatBufPtr, UINT64 Unused);
UINT64 SysFstatHandler       (UINT64 Fd, UINT64 StatBufPtr);
UINT64 SysNewFstatAtHandler  (UINT64 DirFd, UINT64 PathPtr, UINT64 StatBufPtr, UINT64 Flags);
UINT64 SysGetdents64Handler  (UINT64 Fd, UINT64 DirpPtr, UINT64 Count);
UINT64 SysEpollCreateHandler (UINT64 Flags);
UINT64 SysEpollCtlHandler    (UINT64 EpollFd, UINT64 Op, UINT64 Fd, UINT64 EventPtr);
UINT64 SysEpollWaitHandler   (UINT64 EpollFd, UINT64 EventsPtr, 
                              UINT64 MaxEvents, UINT64 Timeout);
UINT64 SysPollHandler        (UINT64 FdsPtr, UINT64 Nfds, UINT64 Timeout);
UINT64 SysFcntlHandler       (UINT64 Fd, UINT64 Cmd, UINT64 Arg);
UINT64 SysFtruncateHandler   (UINT64 Fd, UINT64 Length);

/* Directory operations */
UINT64 SysGetcwdHandler      (UINT64 BufPtr, UINT64 Size);
UINT64 SysChdirHandler       (UINT64 PathPtr);
UINT64 SysFchdirHandler      (UINT64 Fd);
UINT64 SysMkdirHandler       (UINT64 PathPtr, UINT64 Mode);
UINT64 SysMkdirAtHandler     (UINT64 DirFd, UINT64 PathPtr, UINT64 Mode);
UINT64 SysRmdirHandler       (UINT64 PathPtr);
UINT64 SysUnlinkHandler      (UINT64 PathPtr);
UINT64 SysUnlinkAtHandler    (UINT64 DirFd, UINT64 PathPtr, UINT64 Flags);

/* Memory */
UINT64 SysBrkHandler         (UINT64 NewBrk);
UINT64 SysMmapHandler        (UINT64 Addr, UINT64 Len, UINT64 Prot, UINT64 Flags, UINT64 Fd, UINT64 Off);
UINT64 SysMunmapHandler      (UINT64 Addr, UINT64 Len);
UINT64 SysMprotectHandler    (UINT64 Addr, UINT64 Len, UINT64 Prot);
UINT64 SysShmGetHandler      (UINT64 Key, UINT64 Size, UINT64 ShmFlg);
UINT64 SysShmAtHandler       (UINT64 ShmId, UINT64 Addr, UINT64 ShmFlg);
UINT64 SysShmDtHandler       (UINT64 Addr);
UINT64 SysShmCtlHandler      (UINT64 ShmId, UINT64 Cmd, UINT64 Buf);

/* Pipe */
UINT64 SysPipeHandler(UINT64 PipefdPtr);
UINT64 SysPipe2Handler(UINT64 PipefdPtr, UINT64 Flags);

/* Process */
UINT64 SysExitHandler        (UINT64 Code);
UINT64 SysGetPidHandler      (VOID);
UINT64 SysGetPpidHandler     (VOID);
UINT64 SysSetPgidHandler     (UINT64 Pid, UINT64 Pgid);
UINT64 SysGetGroupsHandler   (UINT64 Size, UINT64 ListPtr);
UINT64 SysSetGroupsHandler   (UINT64 Size, UINT64 ListPtr);
UINT64 SysForkHandler      (VOID);
UINT64 SysCloneHandler     (UINT64 Flags, UINT64 ChildStack, UINT64 ParentTid, UINT64 ChildTid, UINT64 Tls);
UINT64 SysWait4Handler     (UINT64 Pid, UINT64 StatusPtr, UINT64 Options, UINT64 RusagePtr);
UINT64 SysExitGroupHandler (UINT64 Code);
UINT64 SysArchPrctlHandler (UINT64 Code, UINT64 Addr);
UINT64 SysSetTidAddrHandler(UINT64 Ptr);
UINT64 SysFutexHandler     (UINT64 Uaddr, UINT64 Op, UINT64 Val, UINT64 Timeout, UINT64 Uaddr2, UINT64 Val3);
UINT64 SysExecveHandler(UINT64 PathPtr, UINT64 ArgvPtr, UINT64 EnvPtr);
UINT64 SysPauseHandler(VOID);

/* Exposed from Scheduler.c for fork. */
EXTERN(VOLATILE INT, NextPid);

/* Credentials */
UINT64 SysGetUidHandler      (VOID);
UINT64 SysGetEuidHandler     (VOID);
UINT64 SysGetGidHandler      (VOID);
UINT64 SysGetEgidHandler     (VOID);
UINT64 SysSetUidHandler      (UINT64 NewUid);
UINT64 SysSetGidHandler      (UINT64 NewGid);
UINT64 Sys2KosGetPwUidHandler       (UINT64 Uid, UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosGetPwNamHandler       (UINT64 NamePtr, UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosCheckPassHandler      (UINT64 NamePtr, UINT64 PassPtr);
UINT64 Sys2KosGetCurrentUidHandler  (VOID);
UINT64 Sys2KosGetCurrentGidHandler  (VOID);
UINT64 Sys2KosSetCurrentUidHandler  (UINT64 NewUid);
UINT64 Sys2KosSetCurrentGidHandler  (UINT64 NewGid);

/* Misc */
UINT64 SysRebootHandler             (UINT64 Magic1, UINT64 Magic2, UINT64 Cmd, UINT64 Arg, UINT64 Unused1, UINT64 Unused2);
UINT64 SysUmount2Handler            (UINT64 TargetPtr, UINT64 Flags);
UINT64 Sys2KosSmpCountHandler       (VOID);
UINT64 Sys2KosSmpInfoHandler        (UINT64 Index, UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosGetTicksHandler       (VOID);
UINT64 Sys2KosStdoutWriteHandler    (UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosStderrWriteHandler    (UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosStdwarnWriteHandler   (UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosStdinReadHandler      (UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosKObjOpenHandler       (UINT64 PathPtr, UINT64 Access);
UINT64 Sys2KosKObjCloseHandler      (UINT64 Handle);
UINT64 Sys2KosKObjReadHandler       (UINT64 Handle, UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosKObjWriteHandler      (UINT64 Handle, UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosGdlHandler(UINT64 Cmd, UINT64 A1, UINT64 A2, UINT64 A3,
                         UINT64 A4, UINT64 A5);
UINT64 Sys2KosBaseconShutdownHandler(VOID);

UINT64 SysKillHandler          (UINT64 Pid, UINT64 Signum);
UINT64 SysRtSigActionHandler   (UINT64 Signum, UINT64 ActPtr,
                                UINT64 OldActPtr, UINT64 Sigsetsize);
UINT64 SysRtSigProcmaskHandler (UINT64 How, UINT64 SetPtr,
                                UINT64 OldSetPtr, UINT64 Sigsetsize);
UINT64 SysRtSigReturnHandler   (VOID);

UINT64 Sys2KosClipboardSetHandler(UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosClipboardGetHandler(UINT64 BufPtr, UINT64 Size);

UINT64 Sys2KosMemInfoHandler(UINT64 BufPtr, UINT64 Size);
UINT64 Sys2KosSmbiosMemHandler(UINT64 BufPtr, UINT64 Size);

UINT64 Sys2kosInputSubscribeHandler(UINT64 DeviceMask, UINT64 Flags);
UINT64 Sys2kosInputUnsubscribeHandler(UINT64 Unused);

UINT64 SysRtSigactionHandler(UINT64, UINT64, UINT64, UINT64);
UINT64 SysRtSigprocmaskHandler(UINT64, UINT64, UINT64, UINT64);
UINT64 SysRtSigreturnHandler(VOID);
UINT64 SysRtSigpendingHandler(UINT64, UINT64);

UINT64 SysSocketHandler(UINT64, UINT64, UINT64);
UINT64 SysSocketpairHandler(UINT64, UINT64, UINT64, UINT64);
UINT64 SysSendHandler(UINT64, UINT64, UINT64, UINT64);
UINT64 SysRecvHandler(UINT64, UINT64, UINT64, UINT64);
UINT64 SysBindHandler(UINT64, UINT64, UINT64);
UINT64 SysListenHandler(UINT64, UINT64);
UINT64 SysConnectHandler(UINT64, UINT64, UINT64);
UINT64 SysAcceptHandler(UINT64, UINT64, UINT64);
UINT64 SysGetsocknameHandler(UINT64 Fd, UINT64 AddrPtr, UINT64 AddrLenPtr);