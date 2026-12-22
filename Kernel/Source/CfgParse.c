#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Mem/Paging.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <KObj/KObj.h>
#include <CfgParse.h>
#include <Io/StdIo.h>
#include <Return.h>
#include <Fs/Vfs.h>
#include <Elf.h>
#include <Env.h>

#define CFGPARSE_TIMEOUT_MS 5000

/* Find task by PID (helper) */
STATIC Task *FindTaskByPid(INT Pid) {
    extern Task *TaskRing;
    if (!TaskRing) return NULLPTR;
    Task *It = TaskRing->Next;
    do {
        if (It->Pid == Pid) return It;
        It = It->Next;
    } while (It != TaskRing->Next);
    return NULLPTR;
}

INT CfgParseRun(CONST CHAR *FilePath, CONST CHAR *Key,
                CHAR *OutBuf, UINT32 OutSize) {
    if (!FilePath || !OutBuf || OutSize == 0)
        RETURN(INCORRECT_VALUE);
    OutBuf[0] = '\0';

    /* 1. Find cfgparse binary in PATH (or as module) */
    CHAR BinPath[PATH_MAX];
    if (EnvResolveExec("cfgparse", BinPath, sizeof(BinPath)) != SUCCESS) {
        StdErrPrintf("cfgparse: binary not found in PATH\n");
        RETURN(NOT_FOUND);
    }

    /* 2. Create capture KObj for stdout */
    KObj *Capture = StdIoCreateConsole("cfgparse-capture");
    if (!Capture) {
        StdErrPrintf("cfgparse: cannot create capture KObj\n");
        RETURN(NO_MEMORY);
    }

    /* 3. Detect module: prefix */
    BOOL IsModule = FALSE;
    CHAR ModuleName[NAME_MAX + 1];
    if (StrnCmp(BinPath, "module:", 7) == 0) {
        IsModule = TRUE;
        StrnCpy(ModuleName, BinPath + 7, sizeof(ModuleName) - 1);
        ModuleName[sizeof(ModuleName) - 1] = '\0';
    }

    /* 4. Build argv */
    CONST CHAR *ArgV[4];
    INT ArgC = 0;
    ArgV[ArgC++] = "cfgparse";
    ArgV[ArgC++] = FilePath;
    if (Key) ArgV[ArgC++] = Key;

    /* 5. Load ELF */
    UINT64 *Pml4 = NULLPTR;
    UINT64 Entry = 0, Sp = 0, HeapStart = 0;
    INT Rc;

    if (IsModule) {
        /* Load from Limine module */
        Rc = ElfLoadFromModule(ModuleName, &Pml4, &Entry, &Sp, &HeapStart,
                               ArgC, ArgV);
        if (Rc != SUCCESS) {
            KObjUnref(Capture);
            StdErrPrintf("cfgparse: module '%s' load failed (%d)\n",
                         ModuleName, Rc);
            RETURN(Rc);
        }
    } else {
        /* Load from VFS file */
        VfsFile *BinFile = NULLPTR;
        Rc = VfsOpen(VfsCurrentDir, BinPath, VFS_O_READ, &BinFile);
        if (Rc != SUCCESS) {
            KObjUnref(Capture);
            StdErrPrintf("cfgparse: cannot open '%s' (%d)\n", BinPath, Rc);
            RETURN(Rc);
        }
        Rc = ElfLoadFromFile(BinFile, &Pml4, &Entry, &Sp, &HeapStart,
                             ArgC, ArgV);
        VfsClose(BinFile);
        if (Rc != SUCCESS) {
            KObjUnref(Capture);
            StdErrPrintf("cfgparse: ELF load failed (%d)\n", Rc);
            RETURN(Rc);
        }
    }

    /* 6. Create task */
    INT Pid = UserTaskCreateFromPageTable(Pml4, Entry, Sp, HeapStart,
                                          "cfgparse");
    if (Pid < 0) {
        KObjUnref(Capture);
        PagingDestroyUserAddressSpace(Pml4);
        StdErrPrintf("cfgparse: cannot create task (%d)\n", Pid);
        RETURN(Pid);
    }

    /* 7. Override task's stdout to capture output */
    Task *T = FindTaskByPid(Pid);
    if (T) {
        if (T->StdoutObj) KObjUnref(T->StdoutObj);
        T->StdoutObj = Capture;
        KObjRef(Capture);
    }

    /* 8. Wait for completion */
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(CFGPARSE_TIMEOUT_MS);
    while (TaskIsAlive(Pid)) {
        if ((TimerTicks() - Start) > Timeout) {
            StdErrPrintf("cfgparse: timeout\n");
            SchedulerKill(Pid);
            KObjUnref(Capture);
            RETURN(TIMEOUT);
        }
        TimerSleep(5);
    }
    ReapZombies();

    /* 9. Read captured output */
    UINT32 Got = 0;
    Rc = StdIoReadFrom(Capture, OutBuf, OutSize - 1, &Got);
    if (Rc == SUCCESS && Got > 0) {
        OutBuf[Got] = '\0';
        while (Got > 0 && (OutBuf[Got-1] == '\n' || OutBuf[Got-1] == '\r')) {
            OutBuf[--Got] = '\0';
        }
    }
    KObjUnref(Capture);
    RETURN(SUCCESS);
}