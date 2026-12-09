#include <Security/Integrity.h>
#include <Time/Timer.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Return.h>
#include <Fatal.h>

#define KSYSCHK_INTERVAL_MS        (2 * 60 * 1000)
#define KSYSCHK_CHUNKS_PER_TICK    64
#define KSYSCHK_NAME               "ksyschk"

STATIC VOID KsysChkThread(VOID) {
    if (!IntegrityIsReady()) {
        StdWarnPrintf("ksyschk: integrity not ready, exiting\n");
        TaskExit(0);
    }

    UINT32 Total = IntegrityGetChunkCount();
    if (Total == 0) {
        StdWarnPrintf("ksyschk: no chunks to check, exiting\n");
        TaskExit(0);
    }

    StdOutPrintf("ksyschk: started (interval %u ms, %u chunks, %u per tick)\n",
                 KSYSCHK_INTERVAL_MS, Total, KSYSCHK_CHUNKS_PER_TICK);

    UINT32 Cursor = 0;
    UINT32 Passes = 0;

    for (;;) {
        TimerSleep(KSYSCHK_INTERVAL_MS);

        for (UINT32 I = 0; I < KSYSCHK_CHUNKS_PER_TICK; I++) {
            INT Rc = IntegrityCheckChunk(Cursor);

            if (Rc == CHECK_ERROR) {
                Fatal("kernel corruption detected");
            }
            if (Rc == NOT_READY) {
                TaskExit(0);
            }

            Cursor++;
            if (Cursor >= Total) {
                Cursor = 0;
                Passes++;
            }
        }
    }
}

VOID KsysChkStart(VOID) {
    if (!IntegrityIsReady()) {
        StdWarnPrintf("ksyschk: skipping start (no integrity data)\n");
        RETURN();
    }

    INT Pid = TaskCreate(KsysChkThread, KSTACK_SIZE, KSYSCHK_NAME);
    if (Pid < 0) {
        StdErrPrintf("ksyschk: TaskCreate failed (%d)\n", Pid);
    }
}