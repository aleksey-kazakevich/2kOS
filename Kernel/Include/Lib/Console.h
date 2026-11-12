#pragma once

#include <Types.h>

/*
 * Prompt the user for a line of input on the current task's stdin.
 *
 * If Echo is TRUE, typed characters are echoed to stdout; if FALSE,
 * nothing is printed (used for password prompts).
 *
 * Returns TRUE if a line was read, FALSE on EOF / read error.
 * Out is always NUL-terminated.
 */
BOOL PromptLine(const CHAR *Prompt, CHAR *Out, USIZE OutSize, BOOL Echo);
