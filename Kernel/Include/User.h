#pragma once

#include <SpinLock.h>
#include <Types.h>

#define USER_NAME_MAX     32
#define USER_HOME_MAX     128
#define USER_SHELL_MAX    64
#define USER_SALT_MAX     32
#define USER_HASH_MAX     65
#define USER_MAX_USERS    32
#define USER_MAX_GROUPS   32
#define USER_MAX_MEMBERS  64
#define USER_MAX_GROUPS_PER_TASK 32

typedef UINT32 uid_t;
typedef UINT32 gid_t;

#define UID_ROOT    0
#define GID_ROOT    0
#define UID_NOBODY  65534
#define GID_NOGROUP 65534
#define UID_GUEST   1000
#define GID_GUEST   1000

#define PASSWD_FILE "/etc/passwd"
#define GROUP_FILE  "/etc/group"
#define SHADOW_FILE "/etc/shadow"
#define SUDOERS_FILE "/etc/sudoers"

typedef struct {
    uid_t Uid;
    gid_t Gid;
    CHAR  Name[USER_NAME_MAX];
    CHAR  Home[USER_HOME_MAX];
    CHAR  Shell[USER_SHELL_MAX];
    BOOL  Valid;
} User;

typedef struct {
    gid_t Gid;
    CHAR  Name[USER_NAME_MAX];
    uid_t Members[USER_MAX_MEMBERS];
    UINT32 MemberCount;
    BOOL  Valid;
} Group;

VOID UserInit(VOID);
INT  UserLoadFromRoot(VOID);

CONST User  *UserFindByName(CONST CHAR *Name);
CONST User  *UserFindByUid(uid_t Uid);
CONST Group *GroupFindByName(CONST CHAR *Name);
CONST Group *GroupFindByGid(gid_t Gid);

INT UserCheckPassword(CONST CHAR *Name, CONST CHAR *Password);

UINT32 UserGetGroups(uid_t Uid, gid_t *OutGroups, UINT32 Max);

VOID UserDump(VOID);

/* ============================================================================
 * Current session user
 *
 * The "session user" is who is sitting at the graphical console. It is
 * NOT the same as GetCurrentTask()->Euid: kernel threads (WM dispatcher,
 * taskbar redraw, terminal worker) are always created with Euid = 0 and
 * must not be used to decide whether a shell prompt is "#" or "$".
 * ========================================================================== */

VOID        UserSetCurrent(uid_t Uid, gid_t Gid);
uid_t       UserGetCurrentUid(VOID);
gid_t       UserGetCurrentGid(VOID);
CONST User *UserGetCurrent(VOID);
CONST CHAR *UserGetCurrentName(VOID);

/* ============================================================================
 * Sudoers
 *
 * A tiny subset of the Linux sudoers format:
 *
 *     <user> ALL = (root) [NOPASSWD:] <cmd>[, <cmd>...]
 *
 *   <user>      user name, or "ALL"
 *   ALL         host (only ALL is supported)
 *   (root)      target user (only (root) and (ALL) are supported)
 *   NOPASSWD:   run without a password
 *   <cmd>       absolute path, or "ALL"
 *
 * Example:
 *
 *     guest ALL = (root) ALL
 *     guest ALL = (root) NOPASSWD: /bin/mount, /bin/umount
 *
 * The matching rule uses the Linux model: the password to verify is
 * the *caller's* password, not root's. If you want "sudo asks for the
 * root password" semantics, do not use sudoers at all — use `su`.
 * ========================================================================== */

typedef enum {
    SUDOERS_DENY = 0,
    SUDOERS_ALLOW,           /* allowed, caller's password required */
    SUDOERS_ALLOW_NOPASSWD,  /* allowed, no password required       */
} SudoersResult;

/* Load /etc/sudoers. Replaces any previously loaded rules.
 * Safe to call at any time; if the file is missing, the rule table
 * becomes empty (every non-root sudo call is denied). */
INT  SudoersLoad(VOID);

/* Check whether Uid may run CmdPath via sudo.
 * CmdPath must be the fully-resolved absolute path (e.g. "/bin/ls"). */
SudoersResult SudoersCheck(uid_t Uid, CONST CHAR *CmdPath);

/* Same, but resolves CmdName against /bin and /usr/bin first. */
SudoersResult SudoersCheckByName(uid_t Uid, CONST CHAR *CmdName);

/* Dump the parsed rules to stdout. */
VOID SudoersDump(VOID);

INT UserSnapshotByName(CONST CHAR *Name, User *Out);
INT UserSnapshotByUid(uid_t Uid, User *Out);

UINT32 UserGroupCount(uid_t Uid);


BOOL UserAnyPasswordSet(VOID);
BOOL UserHasPassword(CONST CHAR *Name);