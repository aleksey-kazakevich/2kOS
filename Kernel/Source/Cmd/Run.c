#include <Mem/Allocator.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Lib/StdIo.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Basecon.h>
#include <Cmd/Run.h>
#include <Return.h>
#include <Cmd.h>
#include <Elf.h>
#include <Rgb.h>
#include <Env.h>

// ============================================================================
// HELP
// ============================================================================

STATIC VOID CmdRunHelp(VOID) {
    StdOutPrintf("\n");
}

// ============================================================================
// WAIT FOR PROGRAM
// ============================================================================

// We are waiting for the task with the given PID to be completed.
// Returns the completion code or -1 in case of an error.
STATIC INT CmdRunWait(INT Pid) {
    if (Pid < 0) return -1;

    // If the task is already dead, don't wait.
    if (!TaskIsAlive(Pid)) {
        return 0;
    }

    Basecon *Con = BaseconGet();

    // Switching Basecon to standby mode
    if (Con) {
        Con->WaitingForProgram = TRUE;
        Con->WaitingPid = Pid;
    }

    // We are waiting for completion.
    // We use TimerSleep in order not to spin the CPU at 100%.
    // We check it every 10 ms.
    while (TaskIsAlive(Pid)) {
        TimerSleep(10);
    }

    // We take the zombies and free up the resources.
    ReapZombies();

    // Returning Basecon to normal mode.
    if (Con) {
        Con->WaitingForProgram = FALSE;
        Con->WaitingPid = -1;
    }

    return 0;
}

// ============================================================================
// HANDLER
// ============================================================================

INT CmdRunHandler(INT ArgC, CONST CHAR *ArgV[]) {
    if (ArgC < 2) {
        CmdRunHelp();
        return -1;
    }
    
    BOOL NoWait = FALSE;
    INT StartIdx = 1;
    for (INT I = 1; I < ArgC; I++) {
        if (StrCmp(ArgV[I], "--no-wait") == 0 || StrCmp(ArgV[I], "-b") == 0) {
            NoWait = TRUE;
            StartIdx = I + 1;
            break;
        }
    }
    
    if (StartIdx >= ArgC) {
        CmdRunHelp();
        return -1;
    }
    
    CHAR ResolvedPath[PATH_MAX];
    CONST CHAR *Path = ArgV[StartIdx];
    
    /* Check if it's a module reference */
    BOOL IsModule = FALSE;
    CHAR ModuleName[NAME_MAX + 1];
    if (StrnCmp(Path, "module:", 7) == 0) {
        IsModule = TRUE;
        StrnCpy(ModuleName, Path + 7, sizeof(ModuleName) - 1);
        ModuleName[sizeof(ModuleName) - 1] = '\0';
    }
    
    /* Resolve through PATH if not a module */
    if (!IsModule) {
        BOOL LooksLikePath = (StrChr(Path, '/') != NULLPTR) ||
                             (StrStr(Path, "::") != NULLPTR);
        if (!LooksLikePath) {
            if (EnvResolveExec(Path, ResolvedPath, sizeof(ResolvedPath)) == SUCCESS) {
                /* Check if resolved to a module */
                if (StrnCmp(ResolvedPath, "module:", 7) == 0) {
                    IsModule = TRUE;
                    StrnCpy(ModuleName, ResolvedPath + 7, sizeof(ModuleName) - 1);
                    ModuleName[sizeof(ModuleName) - 1] = '\0';
                } else {
                    Path = ResolvedPath;
                }
            }
        }
    }
    
    UINT64 *Pml4 = NULLPTR;
    UINT64 Entry = 0;
    UINT64 Sp = 0;
    UINT64 HeapStart = 0;
    INT ProgArgC = ArgC - StartIdx;
    CONST CHAR **ProgArgV = &ArgV[StartIdx];
    INT Rc;
    
    if (IsModule) {
        /* Load from Limine module */
        Rc = ElfLoadFromModule(ModuleName, &Pml4, &Entry, &Sp, &HeapStart,
                               ProgArgC, ProgArgV);
        if (Rc != SUCCESS) {
            StdErrPrintf("run: module load failed (%d): %s\n",
                         Rc, ReturnCode2String(Rc));
            return -1;
        }
    } else {
        /* Load from VFS file */
        VfsFile *File = NULLPTR;
        Rc = VfsOpen(VfsCurrentDir, Path, VFS_O_READ, &File);
        if (Rc != SUCCESS) {
            StdErrPrintf("cannot open '%s'\n", Path);
            return -1;
        }
        
        Elf64Ehdr Ehdr;
        UINT32 Rd = 0;
        VfsSeek(File, 0, SEEK_SET);
        Rc = VfsRead(File, &Ehdr, sizeof(Ehdr), &Rd);
        if (Rc != SUCCESS || Rd != sizeof(Ehdr)) {
            StdErrPrintf("cannot read ELF header\n");
            VfsClose(File);
            return -1;
        }
        
        if (*(CONST UINT32 *)Ehdr.EIdent != ELF_MAGIC ||
            Ehdr.EIdent[4] != ELFCLASS64 ||
            Ehdr.EIdent[5] != ELFDATA2LSB ||
            Ehdr.EMachine != EM_X86_64) {
            StdErrPrintf("'%s' is not a valid ELF64\n", Path);
            VfsClose(File);
            return -1;
        }
        
        Rc = ElfLoadFromFile(File, &Pml4, &Entry, &Sp, &HeapStart,
                             ProgArgC, ProgArgV);
        VfsClose(File);
        if (Rc != SUCCESS) {
            StdErrPrintf("run: ELF load failed (%d): %s\n",
                         Rc, ReturnCode2String(Rc));
            return -1;
        }
    }
    
    INT Pid = UserTaskCreateFromPageTable(Pml4, Entry, Sp, HeapStart,
                                          IsModule ? ModuleName : Path);
    if (Pid < 0) {
        StdErrPrintf("run: cannot create task (%d)\n", Pid);
        PagingDestroyUserAddressSpace(Pml4);
        return -1;
    }
    
    if (!NoWait) {
        CmdRunWait(Pid);
    }
    
    return 0;
}

// ============================================================================
// REGISTER
// ============================================================================

INT CmdRunRegister(VOID) {
    return CmdRegisterBuiltin("run", "Run ELF executable", CmdRunHandler);
}