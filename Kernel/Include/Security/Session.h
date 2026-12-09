#pragma once

#include <Types.h>

/*
 * Console session — login prompt and shell launcher.
 *
 * Runs in its own kernel thread ("ksession"). Loops forever:
 *   1. Show "2kOS login: " / "Password: "
 *   2. Verify via UserCheckPassword() with anti-bruteforce delays
 *   3. Apply the user's credentials to the calling task (CredApplyUser)
 *   4. Set VfsCurrentDir to the user's home
 *   5. Start the Basecon shell
 *   6. Wait for the shell to exit (logout / exit)
 *   7. Reset creds to root and loop
 *
 * The thread is started by KMain() instead of calling
 * BaseconInputStart() directly.
 */

VOID SessionStart(VOID);

/*
 * SessionLogout — request the current shell to exit and return to the
 * login prompt. Safe to call from the shell callback.
 */
VOID SessionRequestLogout(VOID);

/* TRUE if a login session is currently active (creds applied). */
BOOL SessionIsLoggedIn(VOID);

/* uid/gid of the currently logged-in user, or UID_ROOT before login. */
UINT32 SessionGetUid(VOID);
UINT32 SessionGetGid(VOID);