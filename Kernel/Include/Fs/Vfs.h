#pragma once

#include <Drivers/Disk/DiskMgr.h>
#include <Types.h>
#include <List.h>

// ============================================================================
// CONSTANTS
// ============================================================================

// File types
#define FT_UNKNOWN   0
#define FT_REG_FILE  1
#define FT_DIR       2
#define FT_CHRDEV    3
#define FT_BLKDEV    4
#define FT_FIFO      5
#define FT_SOCK      6
#define FT_SYMLINK   7

// Opening flags
#define VFS_O_READ      (1u << 16)   /* open for reading                  */
#define VFS_O_WRITE     (1u << 17)   /* open for writing                  */
#define VFS_O_CREAT     (1u << 18)   /* create the file if it is missing  */
#define VFS_O_TRUNC     (1u << 19)   /* truncate to zero length on open   */
#define VFS_O_APPEND    (1u << 20)   /* all writes go to the end of file  */
#define VFS_O_EXCL      (1u << 21)   /* with VFS_O_CREAT: fail if exists  */

#define VFS_O_ACCMODE   (VFS_O_READ | VFS_O_WRITE)

#define PATH_MAX     4096
#define NAME_MAX     255

#define SEEK_SET     0
#define SEEK_CUR     1
#define SEEK_END     2

// ============================================================================
// STRUCTURES
// ============================================================================

// Forward declarations
struct VfsInode;
struct VfsFile;

// Operations with inodes (metadata)
typedef struct VfsOperations {
    INT (*Lookup)(struct VfsInode *Dir, CONST CHAR *Name, struct VfsInode **Result);
    INT (*Create)(struct VfsInode *Dir, CONST CHAR *Name, UINT32 Mode, struct VfsInode **Result);
    INT (*Unlink)(struct VfsInode *Dir, CONST CHAR *Name);
    INT (*Mkdir)(struct VfsInode *Dir, CONST CHAR *Name, UINT32 Mode, struct VfsInode **Result);
    INT (*Rmdir)(struct VfsInode *Dir, CONST CHAR *Name);
    INT (*Rename)(struct VfsInode *OldDir, CONST CHAR *OldName, 
                  struct VfsInode *NewDir, CONST CHAR *NewName);
    INT (*Chmod)(struct VfsInode *Inode, UINT32 Mode);
    INT (*Stat)(struct VfsInode *Inode, VOID *StatBuf);
    INT (*ReadDir)(struct VfsInode *Dir, UINT64 *Pos, CHAR *Name, 
                   UINT32 *NameLen, UINT32 *Type);
    INT (*Parent)(struct VfsInode *Inode, struct VfsInode **Parent);
    INT (*GetName)(struct VfsInode *Inode, CHAR *Name, INT MaxLen);
    INT (*Unmount)(struct VfsInode *Root);
    VOID (*Destroy)(struct VfsInode *Inode);
} VfsOperations;

// Operations with open files (data)
typedef struct VfsFileOperations {
    INT (*Read)(struct VfsInode *Inode, UINT64 Offset, VOID *Buf, UINT32 Size, UINT32 *Read);
    INT (*Write)(struct VfsInode *Inode, UINT64 Offset, CONST VOID *Buf, UINT32 Size, UINT32 *Written);
    INT (*Truncate)(struct VfsInode *Inode, UINT64 NewSize);
    INT (*Sync)(struct VfsInode *Inode);
} VfsFileOperations;

// Inode (represents a file or directory)
typedef struct VfsInode {
    UINT32 IMode;        // Type and rights
    UINT32 IUid;
    UINT32 IGid;
    UINT64 ISize;
    UINT64 ICtime;       // Creation time
    UINT64 IMtime;       // Modify time
    UINT64 IAtime;       // Access time
    UINT64 IIno;         // Unique number

    Disk *IDev;          // The device on which the inode is located
    CHAR IFsName[16];    // File system name ("fat32", "exfat")
    
    // Links
    UINT32 INlink;       // Number of hard links
    
    // Operations
    VfsOperations *IOp;
    VfsFileOperations *IFop;

    UINT32 IRefCount;
    
    // Private data of a specific FS
    VOID *IPrivate;
    
    // For caching
    INT IDirty;
    struct VfsInode *INext;  // For list
} VfsInode;

// Open file (file descriptor)
typedef struct VfsFile {
    VfsInode *FInode;
    UINT64 FPos;
    UINT32 FFlags;
    VOID *FPrivate;        // For a specific FS
} VfsFile;

// Structure for registering a file system
typedef struct FileSystem {
    CHAR Name[16];
    INT (*Mount)(Disk *Dev, UINT64 StartLba, UINT64 SectorCount, struct VfsInode **Root);
    INT (*Unmount)(struct VfsInode *Root);
    struct FileSystem *Next;
} FileSystem;

// File statistics
typedef struct VfsStat {
    UINT32 StMode;
    UINT32 StUid;
    UINT32 StGid;
    UINT64 StSize;
    UINT64 StCtime;
    UINT64 StMtime;
    UINT64 StAtime;
    UINT64 StIno;
    UINT32 StNlink;
} VfsStats;

typedef struct {
    CHAR Name[256];
    VfsInode *Inode;
    INT Type;
} MountEntry;

// ============================================================================
// GLOBAL VARIABLES
// ============================================================================

EXTERN(VfsInode, *VfsCurrentDir);
EXTERN(VfsInode, *VfsRootInode);
EXTERN(CHAR, VfsCurrentPath[PATH_MAX]);
EXTERN(CHAR, VfsCurrentDrive[DRIVE_NAME_MAX]);

// ============================================================================
// VFS CORE
// ============================================================================

// Initialization
VOID VfsInit(VOID);

// File system registration
INT VfsRegisterFs(FileSystem *Fs);

CONST CHAR *VfsDetectFilesystemAt(Disk *Dev, UINT64 StartLba);
CONST CHAR *VfsDetectFilesystem(Disk *Dev);

// Mounting
INT VfsMountEx(CONST char *FsName, Disk *Dev,
               UINT64 StartLba, UINT64 SectorCount,
               CONST CHAR *MountName, VfsInode **Root);
/*
 * Same as VfsMountEx but does not change the current directory
 * after mounting. Useful for background mounts (USER.iso),
 * temporary mounts inside commands, and the root-mount pass.
 */
INT VfsMountExNoCd(CONST char *FsName, Disk *Dev,
                   UINT64 StartLba, UINT64 SectorCount,
                   CONST CHAR *MountName, VfsInode **Root);
/* Backwards-compatible wrapper: uses Dev->Name as the mount name. */
INT VfsMount(CONST char *FsName, Disk *Dev,
             UINT64 StartLba, UINT64 SectorCount, VfsInode **Root);
INT VfsUnmount(VfsInode *Root);
INT VfsUnmountDrive(CONST CHAR *DriveName);
INT VfsListMountedDrives(CHAR *Buf, USIZE BufSize);

// Path parsing: "SATA0::/folder/file" -> drive="SATA0", rel="/folder/file"
INT VfsParsePath(CONST CHAR *Path, CHAR *DriveOut, CHAR *RelOut, USIZE OutSize);

// Path resolution
INT VfsWalk(VfsInode *Dir, CONST CHAR *Path, VfsInode **Result);
INT VfsWalkParent(VfsInode *Dir, CONST CHAR *Path, VfsInode **Parent, CHAR *Name);
INT VfsLookup(VfsInode *Dir, CONST CHAR *Name, VfsInode **Result);
INT VfsResolvePath(VfsInode *BaseDir, CONST CHAR *Path, 
                   VfsInode **Parent, CHAR *Name, BOOL FollowLast);

// File operations
INT VfsOpen(VfsInode *Dir, CONST CHAR *Path, UINT32 Flags, VfsFile **File);
INT VfsClose(VfsFile *File);
INT VfsRead(VfsFile *File, VOID *Buf, UINT32 Size, UINT32 *Read);
INT VfsWrite(VfsFile *File, CONST VOID *Buf, UINT32 Size, UINT32 *Written);
INT VfsSeek(VfsFile *File, UINT64 Offset, INT Whence);

// Directory operations
INT VfsMkdir(VfsInode *Dir, CONST CHAR *Path, UINT32 Mode, VfsInode **Result);
INT VfsRmdir(VfsInode *Dir, CONST CHAR *Path);
INT VfsReadDir(VfsInode *Dir, UINT64 *Pos, CHAR *Name, UINT32 *NameLen, UINT32 *Type);

// File management
INT VfsCreate(VfsInode *Dir, CONST CHAR *Path, UINT32 Mode, VfsInode **Result);
INT VfsUnlink(VfsInode *Dir, CONST CHAR *Path);
INT VfsRename(VfsInode *OldDir, CONST CHAR *OldPath, 
              VfsInode *NewDir, CONST CHAR *NewPath);

// Metadata
INT VfsStat(VfsInode *Inode, VfsStats *Stat);
INT VfsChmod(VfsInode *Inode, UINT32 Mode);
INT VfsChown(VfsInode *Inode, UINT32 Uid, UINT32 Gid);
INT VfsSync(VfsInode *Inode);

// Inode management (for FS drivers)
VfsInode *VfsAllocInode(VOID);
VOID VfsFreeInode(VfsInode *Inode);
VOID VfsInodeRef(VfsInode *Inode);
VOID VfsInodeUnref(VfsInode *Inode);
INT VfsParent(VfsInode *Inode, VfsInode **Parent);

// Current directory
INT VfsCd(VfsInode **Dir, CONST CHAR *Path);
VOID VfsUpdateCurrentPath(VOID);
INT VfsBuildPath(VfsInode *Inode, CHAR *Buffer, INT MaxLen);

// Utility
INT BuildCurrentPath(VfsInode *Dir, CONST CHAR *Component, CHAR *Out);
INT VfsGetPathDepth(VfsInode *Inode);

INT VfsGetFirstDriveName(CHAR *Out, USIZE OutSize);

/*
 * Check whether the current task may access Inode with the given
 * requested rights (bitmask: 4 = read, 2 = write, 1 = exec).
 *
 * Returns SUCCESS if allowed, PERMISSION_DENIED otherwise.
 *
 * This is the single gate that every VFS entry point (open, create,
 * unlink, mkdir, rmdir, rename, chmod, chown, ...) must consult
 * before touching the inode. It implements the standard Unix model:
 *   - root (Euid == 0) bypasses read/write, exec still needs an x bit
 *   - owner / group / other bits from IMode
 *   - group membership via CredInGroup()
 */
INT VfsCheckAccess(VfsInode *Inode, UINT32 Want);