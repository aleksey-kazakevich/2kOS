#pragma once

#include <SpinLock.h>
#include <Types.h>

/*
 * System V Shared Memory.
 *
 * Segments live in a fixed-size kernel table. Each segment owns
 * physically contiguous pages that are mapped into the address
 * space of every task that calls shmat(). The segment survives
 * until the last task detaches AND it has been marked for deletion
 * via shmctl(IPC_RMID).
 *
 * Attachments are tracked in a separate global table keyed by
 * (Pid, ShmId), so we don't need to touch the Task structure.
 */

#define SHM_MAX_SEGMENTS   64
#define SHM_MAX_ATTACHES   256
#define SHM_MIN_SIZE       PAGE_SIZE
#define SHM_MAX_SIZE       (64 * 1024 * 1024)   /* 64 MB cap */

/* Linux shmctl commands */
#define SHM_IPC_STAT       2
#define SHM_IPC_SET        3
#define SHM_IPC_RMID       0
#define SHM_IPC_INFO       3

/* shmat flags */
#define SHM_RDONLY         010000   /* O_RDONLY from fcntl.h */
#define SHM_RND            020000
#define SHM_REMAP          040000

/* Special key */
#define SHM_IPC_PRIVATE    0

/* Segment descriptor (kernel-internal) */
typedef struct ShmSegment {
    INT         Key;            /* IPC key (0 = IPC_PRIVATE) */
    UINT32      Size;           /* requested size */
    UINT32      Pages;          /* allocated pages */
    VOID       *VirtAddr;       /* kernel HHDM pointer */
    UINT64      PhysAddr;       /* first physical page */
    UINT32      Mode;           /* permission bits (low 9) */
    UINT32      Cuid;           /* creator uid */
    UINT32      Cgid;           /* creator gid */
    UINT32      Uid;            /* current owner uid */
    UINT32      Gid;            /* current owner gid */
    UINT64      Atime;          /* last shmat time (ticks) */
    UINT64      Dtime;          /* last shmdt time */
    UINT64      Ctime;          /* last shmctl change */
    UINT32      Nattch;         /* current attachments */
    BOOL        MarkedForDeletion;
    BOOL        Used;
    SpinLock    Lock;
} ShmSegment;

/* Attachment record (global table) */
typedef struct ShmAttach {
    INT         Pid;
    INT         ShmId;          /* index in segment table */
    UINT64      UserAddr;       /* address in user space */
    UINT32      Size;
    BOOL        ReadOnly;
    BOOL        Used;
} ShmAttach;

/* Public API */
INT  ShmInit(VOID);
INT  ShmGet(INT Key, UINT32 Size, INT ShmFlg);
UINT64 ShmAt(INT ShmId, UINT64 Addr, INT ShmFlg);
INT  ShmDt(UINT64 Addr);
INT  ShmCtl(INT ShmId, INT Cmd, UINT64 BufPtr);

/* Called from TaskExit / FreeTaskResources */
VOID ShmDetachAllForPid(INT Pid);

/* Diagnostics */
VOID ShmDump(VOID);