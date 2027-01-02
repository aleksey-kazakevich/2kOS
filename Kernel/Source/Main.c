#include <MainIncs.h>

EXTERN(UINTPTR, __stack_chk_guard);
EXTERN(VOID, KsysChkStart(VOID));

BOOL SimdAvailable = FALSE;
BOOL AvxAvailable = FALSE;
BOOL Avx2Available = FALSE;

extern INT VrfVerify(VOID);
extern VOID StartupFindModule(VOID);
extern VOID ExecuteStartupCommands(VOID);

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
    CmdAudioRegister();
}

VOID InitFs(VOID) {
    VfsInit();
#ifdef CONFIG_FS_EXFAT
    ExfatInit();
#endif
#ifdef CONFIG_FS_FAT32
    Fat32Init();
#endif
#ifdef CONFIG_FS_ISO9660
    Iso9660Init();
#endif
}

VOID CheckBootFlags(VOID) {
    if (CmdLineIsFlagSet("quiet") || CmdLineIsFlagSet("QUIET")) {
        GdlDrawString(GdlLayerOf(0),
            "System in boot process. Please wait.", 0, 0, RGB_WHITE, RGB_BLACK);
    } else {
        BaseconSetEnabled(TRUE);
    }
    if (!CmdLineIsFlagSet("nocom") && !CmdLineIsFlagSet("NOCOM")) {
#ifdef CONFIG_COM
        ComInitAll();
#endif
    }
}

STATIC BOOL VfsHasRootVolumeMounted(VOID) {
    Disk *D = DiskMgrGetFirst();
    while (D) {
        if (D->IsRoot && D->CfgFsKind != DISKCFG_FS_NONE) return TRUE;
        for (UINT32 I = 0; I < D->PartitionCount; I++) {
            Partition *P = DiskMgrGetPartition(D, I);
            if (P && P->IsRoot) return TRUE;
        }
        D = DiskMgrGetNext(D);
    }
    return FALSE;
}

STATIC VOID EnsureRootFallback(VOID) {
    if (VfsHasRootVolumeMounted()) {
        StdOutPrintf("root: already mounted, fallback not needed\n");
        return;
    }
    StdOutPrintf("root: no root volume\n");
    EnvSetPath("");
}

STATIC VOID CryptoInit(VOID) {
#ifdef CONFIG_CRYPTO_RNG
    RngInit();
#endif
#ifdef CONFIG_CRYPTO_SHA256
    CryptoSelfTest();
#endif
}

STATIC VOID DetectCpuFeatures(VOID) {
    UINT32 Eax, Ebx, Ecx, Edx;
    Cpuid(1, &Eax, &Ebx, &Ecx, &Edx);
    SimdAvailable = (Edx & (1 << 23)) != 0;
    SimdAvailable |= (Edx & (1 << 25)) != 0;
    if (Ecx & (1 << 28)) {
        AvxAvailable = TRUE;
        Cpuid(7, &Eax, &Ebx, &Ecx, &Edx);
        Avx2Available = (Ebx & (1 << 5)) != 0;
    }
}

STATIC VOID NormalizeCwd(VOID) {
    if (!VfsRootInode) return;
    if (VfsCurrentDir == VfsRootInode) return;
    if (VfsCurrentDir == NULLPTR) {
        VfsCurrentDir = VfsRootInode;
        VfsInodeRef(VfsCurrentDir);
        VfsUpdateCurrentPath();
        return;
    }
    CHAR TmpPath[PATH_MAX];
    if (VfsBuildPath(VfsCurrentDir, TmpPath, sizeof(TmpPath)) != SUCCESS) {
        VfsInode *Old = VfsCurrentDir;
        VfsCurrentDir = VfsRootInode;
        VfsInodeRef(VfsCurrentDir);
        if (Old) VfsInodeUnref(Old);
        VfsUpdateCurrentPath();
        return;
    }
    if (StrnCmp(TmpPath, "MOD::/", 6) == 0) return;

    Disk *D = DiskMgrGetFirst();
    while (D) {
        if (D->IsRoot) {
            CHAR Probe[DRIVE_NAME_MAX + 4];
            SnPrintf(Probe, sizeof(Probe), "%s::/", D->Name);
            if (StrnCmp(TmpPath, Probe, StrLen(Probe)) == 0) return;
        }
        for (UINT32 I = 0; I < D->PartitionCount; I++) {
            Partition *P = DiskMgrGetPartition(D, I);
            if (P && P->IsRoot) {
                CHAR Probe[DRIVE_NAME_MAX + 4];
                SnPrintf(Probe, sizeof(Probe), "%s::/", P->Name);
                if (StrnCmp(TmpPath, Probe, StrLen(Probe)) == 0) return;
            }
        }
        D = DiskMgrGetNext(D);
    }
    VfsInode *Old = VfsCurrentDir;
    VfsCurrentDir = VfsRootInode;
    VfsInodeRef(VfsCurrentDir);
    if (Old) VfsInodeUnref(Old);
    VfsUpdateCurrentPath();
}

STATIC VOID UsbPollTask(VOID) {
    for (;;) {
        TimerSleep(100);
        UsbHubPollAll();
    }
    TaskExit(0);
}

STATIC VOID UsbHidPollTask(VOID) {
    for (;;) {
        ListHead *Pos;
        ListForEach(Pos, &GHcdList) {
            UsbHcd *Hcd = ListEntry(Pos, UsbHcd, Node);
            if (Hcd->Ops && Hcd->Ops->Poll) Hcd->Ops->Poll(Hcd);
        }
        TimerSleep(1);
    }
    TaskExit(0);
}

VOID InitUsb(VOID) {
    StdOutPrintf("usb: initializing stack... ");
    if (UsbInit() != SUCCESS) {
        StdErrPrintf("failed (core init)\n");
        return;
    }
    UsbHubInit();
#ifdef CONFIG_USB_XHCI
    if (XhciInit() != SUCCESS) {
        StdWarnPrintf("no xHCI controllers found\n");
    }
#endif
#ifdef CONFIG_USB_UHCI
    if (UhciInit() != SUCCESS) {
        StdWarnPrintf("no UHCI controllers found\n");
    }
#endif
#ifdef CONFIG_USB_HID_MOUSE
    UsbHidMouseInit();
#endif
#ifdef CONFIG_USB_MASS_STORAGE
    UsbMassStorageInit();
#endif
    TaskCreate(UsbPollTask, KSTACK_SIZE, "usb-poll");
#ifdef CONFIG_USB_HID_MOUSE
    TaskCreate(UsbHidPollTask, KSTACK_SIZE, "usb-hid-poll");
#endif
    StdOutPrintf("done\n");
}

VOID InitEcs(VOID) {
#ifdef CONFIG_EC_IT8518
    It8518EcRegister();
#endif
}

VOID KMain(VOID) {
    UINT64 Cr4 = ReadCr4();
    Cr4 |= (1ULL << 9) | (1ULL << 10);
    WriteCr4(Cr4);

    InitStackProtector();
    DetectCpuFeatures();
    HypervisorDetect();
    MemoryInit();
    SysDeviceInit();
    SysDeviceCreateRoot("SYSROOT");

#ifdef CONFIG_FRAMEBUFFER
    InitFramebuffer();
#endif

#ifdef CONFIG_SECURITY_VRF
    if (VrfVerify() != 0) {
        for (;;) Halt();
    }
    StdOutPrintf("2kvrf: kernel integrity verified\n");
#endif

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

#ifdef CONFIG_GDL
    GdlInit();
#endif

    CmdLineInit();
    CmdLineSet(LimineGetCmdLine());
    CheckBootFlags();

    BOOL LoadedInUefi = IsUefi();
    StdOutPrintf("booted via limine:%s\n", LoadedInUefi ? "uefi" : "bios");

    InitIdt();
    if (InitAcpiAndApic() != SUCCESS) Fatal("failed to initialize apic and acpi");

#ifdef CONFIG_CPU_DETECTION
    CpuRegisterAllBackends();
    CpuInit();
#endif

    InitTimer();
    SmpInit();
    SchedulerInit();
    SyscallInit();
    ShmInit();
    PCacheInit();
    PowerInit();

#ifdef CONFIG_PCI
    PciInit();
#endif
    LocalInterruptsEnable();

#ifdef CONFIG_GDL
    if (GdlInitGpus() != SUCCESS) {
        Fatal("no usable gpu");
    }
#endif

    BootScreenInit();
    CryptoInit();

    DiskMgrInit();
    DiskMgrInitDisks();
    InitFs();
    EnvInit();

    Ps2Init();
#ifdef CONFIG_PS2_KEYBOARD
    Ps2KeyboardInit();
#endif
#ifdef CONFIG_PS2_MOUSE
    Ps2MouseInit();
#endif
    MouseCursorInit();
    KObjInitMouse();
    KObjInitKeyboard();

    BaseconStartConsoleThread();
    ConsoleSelectionInit();

    ChipsetInit();

#ifdef CONFIG_SMBIOS
    SmbiosInit();
#endif

    InitEcs();
#ifdef CONFIG_EC_ABSTRACTION
    EcInit();
#endif

#ifdef CONFIG_AUDIO_AC97
    Ac97Init();
#endif
#ifdef CONFIG_AUDIO_HDA
    HdaInit();
#endif
    AudioInit();

    InitUsb();

    DiskCfgInit();
    EnsureRootFallback();
    NormalizeCwd();

    if (!CmdLineIsFlagSet("noroot") && !CmdLineIsFlagSet("NOROOT")) {
        CHAR RootName[DRIVE_NAME_MAX];
        if (VfsCurrentDir == VfsRootInode) {
            Disk *D = DiskMgrGetFirst();
            BOOL Found = FALSE;
            while (D && !Found) {
                if (D->IsRoot && D->CfgFsKind != DISKCFG_FS_NONE) {
                    SnPrintf(RootName, sizeof(RootName), "%s", D->Name);
                    Found = TRUE;
                    break;
                }
                for (UINT32 I = 0; I < D->PartitionCount && !Found; I++) {
                    Partition *P = DiskMgrGetPartition(D, I);
                    if (P && P->IsRoot) {
                        SnPrintf(RootName, sizeof(RootName), "%s", P->Name);
                        Found = TRUE;
                    }
                }
                for (UINT32 I = 0; I < D->LogicalCount && !Found; I++) {
                    Partition *P = DiskMgrGetLogical(D, I);
                    if (P && P->IsRoot) {
                        SnPrintf(RootName, sizeof(RootName), "%s", P->Name);
                        Found = TRUE;
                    }
                }
                D = DiskMgrGetNext(D);
            }
            if (!Found) {
                CHAR Probe[] = "MOD::/";
                VfsInode *Tmp = NULLPTR;
                if (VfsWalk(VfsRootInode, Probe, &Tmp) == SUCCESS) {
                    VfsInodeUnref(Tmp);
                    StrCpy(RootName, "MOD");
                    Found = TRUE;
                }
            }
            if (Found) {
                VfsCd(&VfsCurrentDir, RootName);
                StdOutPrintf("root: CWD -> %s\n", RootName);
            } else {
                StdWarnPrintf("root: no volume to chdir to; staying on /\n");
            }
        }
    }

    EnvLoadRoot();

#ifdef CONFIG_SECURITY_LOGINCONF
    LoginConfLoad();
#endif

    UserInit();
    UserLoadFromRoot();
    SudoersLoad();

    CmdInit();

#ifdef CONFIG_SECURITY_INTEGRITY
    IntegrityInit();
    if (IntegrityIsReady()) {
        if (IntegritySelfTest() != SUCCESS) {
            Fatal("integrity: selftest failed");
        }
        StdOutPrintf("integrity: selftest ok (%u regions, %u chunks)\n",
                     GKernelRegionCount, IntegrityGetChunkCount());
    } else {
        StdWarnPrintf("integrity: no hash data — ksyschk disabled\n");
    }
#endif

    BaseconSetInputCallback(CmdBaseconHandler, NULLPTR);
    InitCmds();

#ifdef CONFIG_NET_CORE
    NetworkInit();
    InetInit();
    NetworkLateInit();
    DhcpStartOnAllInterfaces(NULLPTR);
#endif

    BaseconSetPromptFixed(TRUE);

    {
        VfsInode *ShadowProbe = NULLPTR;
        if (VfsRootInode &&
            VfsWalk(VfsRootInode, SHADOW_FILE, &ShadowProbe) != SUCCESS) {
            StdWarnPrintf("security: %s not found - nobody can log in\n",
                          SHADOW_FILE);
            StdWarnPrintf("security: run 'user setuproot' from a root shell "
                          "or mount a root volume with /etc/shadow\n");
        } else if (ShadowProbe) {
            VfsInodeUnref(ShadowProbe);
        }
    }

    extern BOOL BaseconEnabled;
    extern Task *GConsoleOutTask;
    BootScreenShutdown();
    BaseconSetEnabled(TRUE);

#ifdef CONFIG_SECURITY_SESSION
    SessionStart();
#endif

    StartupFindModule();
    ExecuteStartupCommands();

    for (;;) Halt();
}