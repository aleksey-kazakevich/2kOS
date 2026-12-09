#include <Security/LoginConf.h>
#include <Lib/Console.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Scheduler.h>
#include <Io/StdIo.h>
#include <Basecon.h>
#include <Return.h>

BOOL PromptLine(CONST CHAR *Prompt, CHAR *Out, USIZE OutSize, BOOL Echo) {
    if (!Out || OutSize == 0) return FALSE;
    Out[0] = '\0';

    UINT8 Mode;
    if (Echo) {
        Mode = BASECON_ECHO_YES;
    } else {
        /* Password input: use the policy from /etc/login.conf. */
        switch (LoginConfGetPasswordEcho()) {
            case LOGIN_ECHO_NO:   Mode = BASECON_ECHO_NONE; break;
            case LOGIN_ECHO_STAR: Mode = BASECON_ECHO_STAR; break;
            case LOGIN_ECHO_YES:  Mode = BASECON_ECHO_YES;  break;
            default:              Mode = BASECON_ECHO_NONE; break;
        }
    }

    if (BaseconGet() != NULLPTR) {
        return BaseconReadLineEx(Prompt, Out, (UINT32)OutSize, Mode);
    }

    /* Legacy fallback: read from StdinObj, echo per Mode. */
    if (Prompt) StdOutPrint(Prompt);

    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->StdinObj) {
        if (Prompt) StdOutPrint("\n");
        return FALSE;
    }

    USIZE N = 0;
    while (N + 1 < OutSize) {
        UINT8 C = 0;
        UINT32 Got = 0;
        INT Rc = StdIoReadFrom(Cur->StdinObj, &C, 1, &Got);
        if (Rc != SUCCESS || Got != 1) break;
        if (C == '\r' || C == '\n') break;
        if (C == 0x7F || C == '\b') {
            if (N > 0) {
                N--;
                if (Mode == BASECON_ECHO_YES)   StdOutPrint("\b \b");
                else if (Mode == BASECON_ECHO_STAR) StdOutPrint("\b \b");
            }
            continue;
        }
        if (C < 0x20) continue;
        Out[N++] = (CHAR)C;
        if (Mode == BASECON_ECHO_YES) {
            CHAR Buf[2] = { (CHAR)C, '\0' };
            StdOutPrint(Buf);
        } else if (Mode == BASECON_ECHO_STAR) {
            StdOutPrint("*");
        }
    }
    Out[N] = '\0';
    if (Prompt) StdOutPrint("\n");
    return TRUE;
}