#pragma once

#include <Types.h>

/*
 * /etc/login.conf — console login policy.
 *
 * Currently only one setting:
 *
 *     PasswordEcho=no    | * | yes
 *
 *   no   — nothing is echoed while the user types a password
 *   *    — each character is shown as '*'
 *   yes  — characters are echoed as typed
 *
 * The file is read once at boot (LoginConfLoad). Missing file ->
 * defaults (PasswordEcho = LOGIN_ECHO_NO).
 */

typedef enum {
    LOGIN_ECHO_NO = 0,    /* silent */
    LOGIN_ECHO_STAR,      /* show '*' per character */
    LOGIN_ECHO_YES,       /* show the character */
} LoginEchoMode;

/* Lifecycle. Call LoginConfLoad() after the root volume is mounted. */
VOID LoginConfInit(VOID);
VOID LoginConfLoad(VOID);

/* Current password echo mode. */
LoginEchoMode LoginConfGetPasswordEcho(VOID);

/* Override at runtime (used by tests / recovery shells). */
VOID LoginConfSetPasswordEcho(LoginEchoMode Mode);

/* Human-readable name: "no", "*", "yes". */
CONST CHAR *LoginConfEchoName(LoginEchoMode Mode);

/* Resolve a string to a mode. Returns TRUE on success. */
BOOL LoginConfEchoFromString(CONST CHAR *Str, LoginEchoMode *Out);

/* Dump the current settings to stdout. */
VOID LoginConfDump(VOID);