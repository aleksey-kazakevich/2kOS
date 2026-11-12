#include <MainIncs.h>

INT LastCode = -0; // ;)
EXTERN(UINTPTR, __stack_chk_guard);

BOOL SimdAvailable = FALSE;
BOOL AvxAvailable = FALSE;
BOOL Avx2Available = FALSE;

VOID MemoryInit(VOID) {
    LowMemInit();
    PhysAllocInit(PhysAllocGet());
    UINT64 LowPhys = LowMemPhysBase();
    if (LowPhys) {
        PhysAllocReserveRange(PhysAllocGet(), LowPhys, LOWMEM_SIZE);
    }
    PagingInit();
    MemoryAllocatorInit();
}

VOID InitStackProtector(VOID) {
    UINT64 Seed = ReadTimeStampCounter();
    Seed ^= ReadCr3();
    Seed ^= (Seed << 13);
    Seed ^= (Seed >> 7);
    Seed ^= (Seed << 17);
    if (Seed == 0) Seed = 0xDEADC0DEBAADF00DULL;

    __stack_chk_guard = Seed;
}

VOID InitCmds(VOID) {
    CmdDiskMgrRegister();
    CmdFormatRegister();
    CmdMountRegister();
    CmdLsRegister();
    CmdRamDiskRegister();
    CmdSysDevRegister();
    CmdRunRegister();
    CmdUnmountRegister();
    NetCmdRegister();
    CmdSuRegister();
    CmdLoginRegister();
    CmdUserRegister();
    CmdSudoRegister();
}

VOID InitFs(VOID) {
    VfsInit();
    ExfatInit();
    Fat32Init();
    Iso9660Init();
}

VOID CheckBootFlags(VOID) {
    if (CmdLineIsFlagSet("quiet") || CmdLineIsFlagSet("QUIET")) {
        GdlDrawString(GdlLayerOf(0), "System in boot process. Please wait.", 0, 0, RGB_WHITE, RGB_BLACK);
    } else {
        BaseconSetEnabled(TRUE);
    }
    if (!CmdLineIsFlagSet("nocom") || !CmdLineIsFlagSet("NOCOM")) {
        ComInitAll();
    }
}

STATIC VOID RegisterUserIso(VOID) {
    if (CmdLineIsFlagSet("nomountuser") || CmdLineIsFlagSet("NOMOUNTUSER")) {
        return;
    }

    /* Try a few likely module strings. */
    struct limine_file *F = NULLPTR;

    STATIC const CHAR *Candidates[] = {
        "USER.iso",
        "user.iso",
        NULLPTR
    };

    for (INT I = 0; Candidates[I]; I++) {
        /* Limine module "string" field is the exact string from limine.conf. */
        F = LimineFindModuleByString(Candidates[I]);
        if (F) break;
        /* Also try matching by path (basename may be embedded). */
        F = LimineFindModuleByPath(Candidates[I]);
        if (F) break;
    }

    if (!F) {
        StdWarnPrintf("useriso: USER.iso module not found, skipping\n");
        return;
    }

    if (!F->address || F->size == 0) {
        StdWarnPrintf("useriso: USER.iso module is empty, skipping\n");
        return;
    }

    INT Rc = IsoMountFromMemory(F->address, F->size, "USER");
    if (Rc != SUCCESS) {
        StdErrPrintf("useriso: mount failed (%d)\n", Rc);
        return;
    }
}

/* Возвращает TRUE, только если смонтирован хотя бы один том,
 * помеченный в disk.cfg как is_root=1. Смонтированный USER
 * сюда НЕ попадает, потому что у него IsRoot == FALSE. */
STATIC BOOL VfsHasRootVolumeMounted(VOID) {
    Disk *D = DiskMgrGetFirst();
    while (D) {
        if (D->IsRoot && D->CfgFsKind != DISKCFG_FS_NONE) return TRUE;
        for (UINT32 I = 0; I < D->PartitionCount; I++) {
            Partition *P = DiskMgrGetPartition(D, I);
            if (P && P->IsRoot) return TRUE;
        }
        for (UINT32 I = 0; I < D->LogicalCount; I++) {
            Partition *P = DiskMgrGetLogical(D, I);
            if (P && P->IsRoot) return TRUE;
        }
        D = DiskMgrGetNext(D);
    }
    return FALSE;
}

STATIC VOID EnsureRootFallback(VOID) {
    /* Проверяем именно is_root-тома, а не любой смонтированный диск.
     * Смонтированный USER не считается корнем. */
    if (VfsHasRootVolumeMounted()) {
        StdOutPrintf("root: already mounted, fallback not needed\n");
        return;
    }

    /* Если is_root-томов нет, но USER уже смонтирован (RegisterUserIso
     * мог это сделать), переиспользуем его, а не монтируем повторно. */
    CHAR UserProbe[] = "USER::/";
    VfsInode *UserRoot = NULLPTR;
    BOOL AlreadyMounted = FALSE;

    if (VfsWalk(VfsRootInode, UserProbe, &UserRoot) == SUCCESS) {
        AlreadyMounted = TRUE;
        VfsInodeUnref(UserRoot);
    }

    if (!AlreadyMounted) {
        Disk *UserDisk = DiskMgrFindDisk("USER");
        if (!UserDisk) {
            StdErrPrintf("root: no root volumes, USER is not registered\n");
            return;
        }
        if (!UserDisk->Read) {
            StdErrPrintf("root: USER disk has no read handler\n");
            return;
        }

        INT Rc = VfsMountExNoCd("iso9660", UserDisk,
                                0, UserDisk->SectorCount,
                                "USER", &UserRoot);
        if (Rc != SUCCESS) {
            StdErrPrintf("root: fallback mount of USER failed (%d)\n", Rc);
            return;
        }
        VfsInodeUnref(UserRoot);
    }

    /* Не трогаем CWD. Пользователь остаётся на namespace root ("/"),
     * а USER доступен как "USER::/...". */
    EnvSet("PATH",  "USER::/");
    EnvSetPath("USER::/");

    StdOutPrintf("root: USER mounted as fallback (BIN=USER::/, PATH=USER::/)\n");
}

STATIC VOID CryptoInit(VOID) {
    RngInit();

    CryptoSelfTest();
}

STATIC VOID DetectCpuFeatures(VOID) {
    UINT32 Eax, Ebx, Ecx, Edx;
    
    Cpuid(1, &Eax, &Ebx, &Ecx, &Edx);
    SimdAvailable = (Edx & (1 << 23)) != 0;  // SSE
    SimdAvailable |= (Edx & (1 << 25)) != 0; // SSE2
    
    if (Ecx & (1 << 28)) {
        AvxAvailable = TRUE;
        Cpuid(7, &Eax, &Ebx, &Ecx, &Edx);
        Avx2Available = (Ebx & (1 << 5)) != 0;
    }
}

/* Если CWD после автоматических монтирований уехал в USER (или другой
 * не-корневой том), возвращаем его в namespace root. Вызывается до
 * того, как пользователь увидит приглашение. */
STATIC VOID NormalizeCwd(VOID) {
    if (!VfsRootInode) return;
    if (VfsCurrentDir == VfsRootInode) return;

    /* Если CWD — это уже namespace root, ничего делать не нужно. */
    if (VfsCurrentDir == NULLPTR) {
        VfsCurrentDir = VfsRootInode;
        VfsInodeRef(VfsCurrentDir);
        VfsUpdateCurrentPath();
        return;
    }

    /* Простейшая проверка: если CWD принадлежит тому, который не
     * is_root (например, USER), — сбрасываем в namespace root. */
    CHAR TmpPath[PATH_MAX];
    if (VfsBuildPath(VfsCurrentDir, TmpPath, sizeof(TmpPath)) != SUCCESS) {
        /* Не смогли построить путь — на всякий случай сбрасываем. */
        VfsInode *Old = VfsCurrentDir;
        VfsCurrentDir = VfsRootInode;
        VfsInodeRef(VfsCurrentDir);
        if (Old) VfsInodeUnref(Old);
        VfsUpdateCurrentPath();
        return;
    }

    /* Если путь начинается с "USER::/" — это не корневой том,
     * сбрасываем в namespace root. Аналогично можно добавить другие
     * не-корневые тома, если они появятся. */
    if (StrnCmp(TmpPath, "USER::/", 8) == 0) {
        VfsInode *Old = VfsCurrentDir;
        VfsCurrentDir = VfsRootInode;
        VfsInodeRef(VfsCurrentDir);
        if (Old) VfsInodeUnref(Old);
        VfsUpdateCurrentPath();
    }
}

VOID KMain(VOID) {
    UINT64 Cr4 = ReadCr4();
    Cr4 |= (1ULL << 9) | (1ULL << 10);
    WriteCr4(Cr4);
    InitStackProtector();
    DetectCpuFeatures();
    HypervisorDetect();
    KDriverInit();
    MemoryInit();
    SysDeviceInit();
    SysDeviceCreateRoot("SYSROOT");
    InitFramebuffer();
    Framebuffer *FB = FramebufferGet();
    if (FB) {
        BaseconInit(FB);
        BaseconClear();
        BaseconSetEnabled(FALSE);
    }
    KObjInit();
    StdIoInit();
    KObjInitNull();
    KObjInitZero();
    GdlInit();
    CmdLineInit();
    CmdLineSet(LimineGetCmdLine());
    CheckBootFlags();
    BOOL LoadedInUefi = IsUefi();
    StdOutPrintf("booted via limine:%s\n", LoadedInUefi ? "uefi" : "bios");
    InitIdt();
    if (InitAcpiAndApic() != SUCCESS) Fatal("failed to initialize apic and acpi");
    CpuRegisterAllBackends();
    CpuInit();
    InitTimer();
    SmpInit();
    SchedulerInit();
    SyscallInit();
    PCacheInit();
    PowerInit();
    PciInit();
    LocalInterruptsEnable();
    if (GdlInitGpus() != SUCCESS) {
        Fatal("no usable gpu");
    }
    CryptoInit();
    BaseconStartConsoleThread();
    DiskMgrInit();
    DiskMgrInitDisks();
    InitFs();
    EnvInit();
    Ps2Init();
    Ps2KeyboardInit();
    Ps2MouseInit();
    MouseCursorInit();
    ConsoleSelectionInit();

    /*
     * Порядок здесь критичен:
     *   1. DiskCfgInit  — читает disk.cfg, монтирует is_root-тома.
     *                     На этом шаге is_root-томов может не быть.
     *   2. RegisterUserIso — монтирует USER (NoCd — CWD не меняется).
     *   3. EnvLoadRoot  — читает /etc/env.conf из namespace root.
     *                     Если файла нет, PATH остаётся дефолтным.
     *   4. EnsureRootFallback — если is_root-томов нет, использует USER
     *                     как fallback и ставит BIN/PATH=USER::/.
     *   5. NormalizeCwd — страховка: если CWD случайно уехал в
     *                     не-корневой том, возвращаем в namespace root.
     */
    DiskCfgInit();
    RegisterUserIso();
    EnvLoadRoot();
    EnsureRootFallback();
    NormalizeCwd();

    UserInit();
    UserLoadFromRoot();
    SudoersLoad();
    CmdInit();
    BaseconSetInputCallback(CmdBaseconHandler, NULLPTR);
    InitCmds();
    NetworkInit();          /* Ethernet, ARP, IPv4, ICMP, UDP, TCP, DNS, DHCP, Loopback */
    NetworkLateInit();      /* E1000Init(), Rtl8139Init() — needs PCI, drives NIC hardware */
    DhcpStartOnAllInterfaces(NULLPTR);
    BaseconSetEnabled(TRUE);
    BaseconSetPromptFixed(TRUE);
    BaseconClear();
    BaseconInputStart();
    for (;;) Halt();
}