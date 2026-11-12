#include <Lib/Console.h>
#include <Lib/String.h>
#include <Io/StdIo.h>
#include <Io/StdOut.h>
#include <Scheduler.h>
#include <Return.h>

BOOL PromptLine(const CHAR *Prompt, CHAR *Out, USIZE OutSize, BOOL Echo) {
    if (!Out || OutSize == 0) return FALSE;
    Out[0] = '\0';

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
                if (Echo) StdOutPrint("\b \b");
            }
            continue;
        }
        if (C < 0x20) continue;

        Out[N++] = (CHAR)C;
        if (Echo) {
            CHAR Buf[2] = { (CHAR)C, '\0' };
            StdOutPrint(Buf);
        }
    }
    Out[N] = '\0';

    if (Prompt) StdOutPrint("\n");
    return TRUE;
}
