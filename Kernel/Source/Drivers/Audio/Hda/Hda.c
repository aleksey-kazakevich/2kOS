#include <Drivers/Audio/Hda.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Allocator.h>
#include <Drivers/Pci.h>
#include <Lib/String.h>
#include <Mem/Paging.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Lib/StdIo.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SysDevice.h>
#include <SpinLock.h>
#include <Asm/Mmio.h>
#include <Hal/Irq.h>
#include <KDriver.h>
#include <Asm/Cpu.h>
#include <Return.h>
#include <Audio.h>

/* ============================================================================
* HDA MMIO Register Map (Intel HDA Spec 1.0a)
* ========================================================================== */
#define HDA_REG_GCAP            0x00   /* Global Capabilities */
#define HDA_REG_VMIN            0x02
#define HDA_REG_VMAJ            0x03
#define HDA_REG_OUTPAY          0x04
#define HDA_REG_INPAY           0x06
#define HDA_REG_GCTL            0x08   /* Global Control */
#define HDA_REG_WAKEEN          0x0C
#define HDA_REG_STATESTS        0x0E   /* Codec state change status */
#define HDA_REG_GSTS            0x10

#define HDA_REG_CORBLBASE       0x40
#define HDA_REG_CORBUBASE       0x44
#define HDA_REG_CORBWP          0x48
#define HDA_REG_CORBRP          0x4A
#define HDA_REG_CORBCTL         0x4C
#define HDA_REG_CORBSTS         0x4D
#define HDA_REG_CORBSIZE        0x4E

#define HDA_REG_RIRBLBASE       0x50
#define HDA_REG_RIRBUBASE       0x54
#define HDA_REG_RIRBWP          0x58
#define HDA_REG_RINTCTL         0x5C
#define HDA_REG_RIRBCTL         0x5D
#define HDA_REG_RIRBSTS         0x5E
#define HDA_REG_RIRBSIZE        0x5F

#define HDA_REG_DPIBLBASE       0x70   /* DMA Position Buffer Lower */
#define HDA_REG_DPIBUBASE       0x74   /* DMA Position Buffer Upper */

#define HDA_REG_IC              0x60   /* Immediate Command */
#define HDA_REG_IR              0x64   /* Immediate Response */
#define HDA_REG_IRS             0x68   /* Immediate Command Status */

#define HDA_REG_INTCTL          0x20   /* Global Interrupt Control */
#define HDA_REG_INTSTS          0x24   /* Global Interrupt Status */

#define HDA_REG_DPIO            0x74   /* DMA Position In/Out */

#define HDA_REG_SD_BASE         0x80   /* Stream Descriptor 0 */
#define HDA_REG_SD_STRIDE       0x20   /* distance between SDs */

/* SD registers (offset from SD_BASE + n*0x20) */
#define HDA_SD_CTL              0x00   /* 24-bit Stream Descriptor Control */
#define HDA_SD_STS              0x03   /* 8-bit Stream Descriptor Status */
#define HDA_SD_LPIB             0x08   /* Link Position In Buffer */
#define HDA_SD_CBL              0x0C   /* Cyclic Buffer Length */
#define HDA_SD_LVI              0x10   /* Last Valid Index */
#define HDA_SD_FIFOS            0x14   /* FIFO Size */
#define HDA_SD_FORMAT           0x16   /* Format */
#define HDA_SD_BDLPL            0x18   /* BDL Pointer Low */
#define HDA_SD_BDLPU            0x1C   /* BDL Pointer Upper */

/* GCTL bits */
#define HDA_GCTL_RESET          (1u << 0)
#define HDA_GCTL_FCNTRL         (1u << 1)
#define HDA_GCTL_UNSOL          (1u << 8)

/* STATESTS */
#define HDA_STATESTS_SCP        0x0007  /* codec presence detect */

/* CORB/RIRB CTL bits */
#define HDA_RBCTL_RUN           (1u << 1)
#define HDA_RBCTL_RST           (1u << 0)
#define HDA_RBCTL_OIE           (1u << 4)  /* overrun irq enable */
#define HDA_RBCTL_CME           (1u << 0)  /* CORB memory error */

/* SD ST bits */
#define HDA_SD_CTL_RESET        (1u << 0)
#define HDA_SD_CTL_RUN          (1u << 1)

/* IRS bits */
#define HDA_IRS_BUSY            (1u << 0)  /* ICB: bit 0 */
#define HDA_IRS_VALID           (1u << 1)  /* IRV: bit 1 */


/* ============================================================================
* HDA Verbs (subset)
* ========================================================================== */
#define HDA_VERB_GET_PARAM          0x000F0000
#define HDA_VERB_GET_SUBSYSTEM_ID   0x000F0200
#define HDA_VERB_GET_FUNC_GROUP     0x000F0000  /* param 0x00 = function type */
#define HDA_VERB_GET_AUDIO_FG       0x000F0000  /* param 0x01 = audio FG */
#define HDA_VERB_GET_PIN_CAP        0x000F0000  /* param 0x09 */
#define HDA_VERB_SET_PIN_WIDGET_CTRL 0x00707000
#define HDA_VERB_SET_CONN_SEL       0x00706000
#define HDA_VERB_SET_AMP_MUTE       0x00700700
#define HDA_VERB_SET_POWER_STATE    0x00705000
#define HDA_VERB_GET_POWER_STATE    0x000F0500

#define HDA_NID_ROOT                0x00
#define HDA_NID_AUDIO_FG            0x01

/* ============================================================================
* Ring buffer sizes (must be power of 2)
* ========================================================================== */
#define HDA_CORB_SIZE       256     /* entries (32-bit each) */
#define HDA_RIRB_SIZE       256
#define HDA_BDL_ENTRIES     1
#define HDA_BDL_ENTRY_SIZE  16      /* bytes per BDL entry */
#define HDA_DMA_BUF_SIZE    65536   /* 64 KB cyclic DMA buffer */
#define HDA_RING_SIZE       65536   /* SPSC ring from AudioWrite */
#define HDA_RING_MASK       (HDA_RING_SIZE - 1)

/* ============================================================================
* State
* ========================================================================== */
typedef struct {
    UINT64 Addr;      /* 64-bit physical address */
    UINT32 Length;
    UINT32 Flags;
} ATTRIBUTE(packed) HdaBdlEntry;

typedef struct {
    /* PCI */
    PciDevice *Pci;
    VOID      *Mmio;          /* HHDM virt */
    UINT64     MmioPhys;
    UINT32     MmioSize;

    /* CORB / RIRB */
    UINT32    *Corb;          /* virt */
    UINT64     CorbPhys;
    UINT32    *Rirb;          /* virt */
    UINT64     RirbPhys;
    VOLATILE UINT16 CorbWp;
    VOLATILE UINT16 RirbRp;

    /* DMA position buffer (2 UINT32: in + out) */
    UINT32    *Dpib;
    UINT64     DpibPhys;

    /* Stream 0 (output) */
    UINT32    *Bdl;           /* virt */
    UINT64     BdlPhys;
    UINT32    *DmaBuf;        /* virt */
    UINT64     DmaBufPhys;

    /* SPSC ring from user-space AudioWrite */
    UINT8     *Ring;
    VOLATILE UINT32 RingHead;
    VOLATILE UINT32 RingTail;

    /* Playback state */
    VOLATILE BOOL  Opened;
    VOLATILE BOOL  Running;
    VOLATILE UINT64 BytesPlayed;
    VOLATILE UINT64 BytesScheduled;
    VOLATILE UINT32 Underruns;
    VOLATILE UINT32 VolumePercent;

    /* Codec discovery */
    UINT8     CodecMask;      /* bit per codec address (0..3) */
    UINT8     FirstCodecAddr; /* 0..3 */

    /* IRQ */
    UINT8     Irq;
    UINT32    Gsi;
    UINT8     Vector;
    VOLATILE UINT32 IrqCount;

    SpinLock  Lock;
    KDriver  *Driver;
    SysDevice *SysDev;
} HdaState;

STATIC HdaState GHda = {0};
STATIC BOOL     GHdaReady = FALSE;

/* ============================================================================
* MMIO helpers
* ========================================================================== */
STATIC INLINE UINT32 HdaRead(UINT32 Reg) {
    return MmioRead32((UINT8*)GHda.Mmio + Reg);
}
STATIC INLINE VOID HdaWrite(UINT32 Reg, UINT32 Val) {
    MmioWrite32((UINT8*)GHda.Mmio + Reg, Val);
}
STATIC INLINE UINT16 HdaRead16(UINT32 Reg) {
    return MmioRead16((UINT8*)GHda.Mmio + Reg);
}
STATIC INLINE VOID HdaWrite16(UINT32 Reg, UINT16 Val) {
    MmioWrite16((UINT8*)GHda.Mmio + Reg, Val);
}
STATIC INLINE UINT8 HdaRead8(UINT32 Reg) {
    return MmioRead8((UINT8*)GHda.Mmio + Reg);
}
STATIC INLINE VOID HdaWrite8(UINT32 Reg, UINT8 Val) {
    MmioWrite8((UINT8*)GHda.Mmio + Reg, Val);
}

/* SD register access */
STATIC INLINE UINT32 HdaSdRead(UINT32 Sd, UINT32 Off) {
    return MmioRead32((UINT8*)GHda.Mmio + HDA_REG_SD_BASE + Sd * HDA_REG_SD_STRIDE + Off);
}
STATIC INLINE VOID HdaSdWrite(UINT32 Sd, UINT32 Off, UINT32 Val) {
    MmioWrite32((UINT8*)GHda.Mmio + HDA_REG_SD_BASE + Sd * HDA_REG_SD_STRIDE + Off, Val);
}
STATIC INLINE UINT16 HdaSdRead16(UINT32 Sd, UINT32 Off) {
    return MmioRead16((UINT8*)GHda.Mmio + HDA_REG_SD_BASE + Sd * HDA_REG_SD_STRIDE + Off);
}
STATIC INLINE VOID HdaSdWrite16(UINT32 Sd, UINT32 Off, UINT16 Val) {
    MmioWrite16((UINT8*)GHda.Mmio + HDA_REG_SD_BASE + Sd * HDA_REG_SD_STRIDE + Off, Val);
}

/* ============================================================================
* CORB / RIRB
* ========================================================================== */
STATIC VOID HdaCorbReset(VOID) {
    HdaWrite8(HDA_REG_CORBCTL, HDA_RBCTL_RST);
    TimerUdelay(100);
    HdaWrite8(HDA_REG_CORBCTL, 0);
    HdaWrite16(HDA_REG_CORBWP, 0);
    HdaWrite16(HDA_REG_CORBRP, 0x80);  /* "reset" value per spec */
    GHda.CorbWp = 0;
}
STATIC VOID HdaCorbStart(VOID) {
    HdaWrite8(HDA_REG_CORBCTL, HDA_RBCTL_RUN);
}
STATIC VOID HdaCorbStop(VOID) {
    HdaWrite8(HDA_REG_CORBCTL, 0);
}

STATIC VOID HdaRirbReset(VOID) {
    HdaWrite8(HDA_REG_RIRBCTL, HDA_RBCTL_RST);
    TimerUdelay(100);
    HdaWrite8(HDA_REG_RIRBCTL, 0);
    HdaWrite16(HDA_REG_RIRBWP, 0x80);
    GHda.RirbRp = 0;
}
STATIC VOID HdaRirbStart(VOID) {
    HdaWrite8(HDA_REG_RIRBCTL, HDA_RBCTL_RUN);
    HdaWrite8(HDA_REG_RINTCTL, 0x05);  /* CME + OIE + response irq */
}
STATIC VOID HdaRirbStop(VOID) {
    HdaWrite8(HDA_REG_RIRBCTL, 0);
    HdaWrite8(HDA_REG_RINTCTL, 0);
}

STATIC VOID HdaCorbSend(UINT32 Verb) {
    UINT16 Wp = GHda.CorbWp;
    GHda.Corb[Wp] = Verb;
    Wp = (Wp + 1) & (HDA_CORB_SIZE - 1);
    GHda.CorbWp = Wp;
    HdaWrite16(HDA_REG_CORBWP, Wp);
}

STATIC BOOL HdaRirbHasResponse(VOID) {
    UINT16 Wp = HdaRead16(HDA_REG_RIRBWP);
    if (Wp == 0x80) return FALSE;  /* RIRB not started / reset state */
    return Wp != GHda.RirbRp;
}
STATIC UINT32 HdaRirbRead(VOID) {
    UINT16 Rp = GHda.RirbRp;
    Rp = (Rp + 1) & (HDA_RIRB_SIZE - 1);
    GHda.RirbRp = Rp;
    return GHda.Rirb[(Rp - 1) & (HDA_RIRB_SIZE - 1)];
}

/* ============================================================================
* Immediate Command (simpler alternative to CORB for init)
* ========================================================================== */
STATIC BOOL HdaIcWaitReady(VOID) {
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(100);
    while (HdaRead16(HDA_REG_IRS) & HDA_IRS_BUSY) {
        if (TimerTicks() - Start > Timeout) return FALSE;
        CpuPause();
    }
    return TRUE;
}

STATIC BOOL HdaIcWaitValid(VOID) {
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(100);
    while (!(HdaRead16(HDA_REG_IRS) & HDA_IRS_VALID)) {
        if (TimerTicks() - Start > Timeout) return FALSE;
        CpuPause();
    }
    return TRUE;
}

STATIC UINT32 HdaIcSend(UINT32 Verb) {
    if (!HdaIcWaitReady()) return 0xFFFFFFFF;
    HdaWrite16(HDA_REG_IRS, HDA_IRS_VALID);
    HdaWrite(HDA_REG_IC, Verb);
    HdaWrite16(HDA_REG_IRS, HDA_IRS_BUSY);
    if (!HdaIcWaitValid()) return 0xFFFFFFFF;
    UINT32 Resp = HdaRead(HDA_REG_IR);
    HdaWrite16(HDA_REG_IRS, HDA_IRS_VALID);
    return Resp;
}

/* ============================================================================
* Codec discovery
* ========================================================================== */
STATIC VOID HdaDiscoverCodecs(VOID) {
    UINT16 Sts = HdaRead16(HDA_REG_STATESTS);
    HdaWrite16(HDA_REG_STATESTS, Sts);  /* clear by writing 1 */
    GHda.CodecMask = (UINT8)(Sts & 0x0F);
    GHda.FirstCodecAddr = 0xFF;
    for (UINT8 I = 0; I < 4; I++) {
        if (GHda.CodecMask & (1u << I)) {
            GHda.FirstCodecAddr = I;
            StdOutPrintf("hda: codec %u present\n", I);
            break;
        }
    }
}

/* ============================================================================
* Verb helpers (build 32-bit verb: codec:node:verb:payload)
* ========================================================================== */
STATIC INLINE UINT32 HdaVerb(UINT8 Codec, UINT8 Nid, UINT16 Verb, UINT8 Payload) {
    return ((UINT32)Codec << 28) | ((UINT32)Nid << 20) |
           ((UINT32)Verb << 8) | Payload;
}

/* ============================================================================
* Codec init — power up audio function group, enable default pin
* ========================================================================== */
STATIC INT HdaInitCodec(UINT8 Codec) {
    UINT32 Resp = HdaIcSend(HdaVerb(Codec, HDA_NID_ROOT, 0xF00, 0x04));
    if (Resp == 0xFFFFFFFF) return NOT_FOUND;

    UINT8 StartNid = (Resp >> 16) & 0xFF;
    UINT8 Count    = Resp & 0xFF;
    UINT8 FgNid    = 0;

    for (UINT8 I = 0; I < Count; I++) {
        UINT8 Nid = StartNid + I;
        UINT32 TypeResp = HdaIcSend(HdaVerb(Codec, Nid, 0xF00, 0x05));
        if ((TypeResp & 0xFF) == 0x01) { /* 0x01 = Audio Function Group */
            FgNid = Nid;
            break;
        }
    }
    if (FgNid == 0) {
        StdWarnPrintf("hda: codec %u: no audio FG found\n", Codec);
        return NOT_FOUND;
    }
    StdOutPrintf("hda: codec %u: Audio FG nid=0x%02X\n", Codec, FgNid);

    HdaIcSend(HdaVerb(Codec, FgNid, 0x705, 0x00));
    TimerMdelay(10);

    STATIC CONST UINT8 PinCandidates[] = { 0x14, 0x1B, 0x17, 0x12, 0x15, 0x18, 0x03, 0x04, 0 };
    UINT8 PinNid = 0;
    for (INT I = 0; PinCandidates[I]; I++) {
        UINT32 WCap = HdaIcSend(HdaVerb(Codec, PinCandidates[I], 0xF00, 0x09));
        if (WCap == 0xFFFFFFFF || ((WCap >> 20) & 0x0F) != 0x04) continue;
        UINT32 Cap = HdaIcSend(HdaVerb(Codec, PinCandidates[I], 0xF00, 0x0C));
        if (Cap != 0xFFFFFFFF && (Cap & (1u << 4))) {
            PinNid = PinCandidates[I];
            break;
        }
    }
    if (PinNid == 0) {
        StdWarnPrintf("hda: codec %u: no output pin found\n", Codec);
        return NOT_FOUND;
    }

    HdaIcSend(HdaVerb(Codec, PinNid, 0x705, 0x00)); /* Power D0 */
    TimerMdelay(5);
    HdaIcSend(HdaVerb(Codec, PinNid, 0x707, 0x40)); /* Pin Control: OUT_EN */
    HdaIcSend(HdaVerb(Codec, PinNid, 0x70C, 0x02)); /* EAPD Enable (для ноутбуков) */
    HdaIcSend(HdaVerb(Codec, PinNid, 0x3B0, 0x7F)); /* Unmute Out + Max Gain */

    UINT32 ConnLen = HdaIcSend(HdaVerb(Codec, PinNid, 0xF00, 0x0E));
    UINT8 NextNid = 0x02;
    if ((ConnLen & 0x7F) > 0) {
        HdaIcSend(HdaVerb(Codec, PinNid, 0x701, 0x00)); /* Select connection 0 */
        UINT32 Entry = HdaIcSend(HdaVerb(Codec, PinNid, 0xF02, 0x00));
        if (Entry != 0xFFFFFFFF && (Entry & 0xFF) != 0) {
            NextNid = Entry & 0xFF;
        }
    }

    UINT8 DacNid = NextNid;
    UINT32 NextWCap = HdaIcSend(HdaVerb(Codec, NextNid, 0xF00, 0x09));
    if (NextWCap != 0xFFFFFFFF && ((NextWCap >> 20) & 0x0F) == 0x02) {
        HdaIcSend(HdaVerb(Codec, NextNid, 0x705, 0x00));
        HdaIcSend(HdaVerb(Codec, NextNid, 0x370, 0x00));
        HdaIcSend(HdaVerb(Codec, NextNid, 0x3B0, 0x7F));
        UINT32 MixEntry = HdaIcSend(HdaVerb(Codec, NextNid, 0xF02, 0x00));
        if (MixEntry != 0xFFFFFFFF && (MixEntry & 0xFF) != 0) {
            DacNid = MixEntry & 0xFF;
        }
    }

    HdaIcSend(HdaVerb(Codec, DacNid, 0x705, 0x00)); /* Power D0 */
    HdaIcSend(HdaVerb(Codec, DacNid, 0x706, 0x10)); /* Stream 1, Channel 0 */
    HdaIcSend(HdaVerb(Codec, DacNid, 0x200, 0x11)); /* Converter Format: 48kHz 16-bit 2ch */
    HdaIcSend(HdaVerb(Codec, DacNid, 0x3B0, 0x7F)); /* Unmute DAC Out + Max Gain */

    StdOutPrintf("hda: codec %u: pin 0x%02X -> mixer 0x%02X -> DAC 0x%02X initialized\n",
                 Codec, PinNid, NextNid, DacNid);

    return SUCCESS;
}


/* ============================================================================
* Controller reset + global init
* ========================================================================== */
STATIC INT HdaControllerReset(VOID) {
    UINT16 Gcap = HdaRead16(HDA_REG_GCAP);
    StdOutPrintf("hda: GCAP=0x%04X\n", Gcap);
    if (Gcap == 0 || Gcap == 0xFFFF) {
        return DEVICE_ERROR;
    }

    UINT32 Gctl = HdaRead(HDA_REG_GCTL);
    HdaWrite(HDA_REG_GCTL, Gctl & ~HDA_GCTL_RESET);

    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(100);
    while (HdaRead(HDA_REG_GCTL) & HDA_GCTL_RESET) {
        if ((TimerTicks() - Start) > Timeout) {
            StdErrPrintf("hda: reset assert timeout\n");
            return TIMEOUT;
        }
        CpuPause();
    }
    TimerUdelay(100);

    HdaWrite(HDA_REG_GCTL, HdaRead(HDA_REG_GCTL) | HDA_GCTL_RESET);

    Start = TimerTicks();
    Timeout = TimerMsToTicks(1000);
    while (!(HdaRead(HDA_REG_GCTL) & HDA_GCTL_RESET)) {
        if ((TimerTicks() - Start) > Timeout) {
            StdErrPrintf("hda: controller reset timeout (GCTL=0x%08X)\n", HdaRead(HDA_REG_GCTL));
            return TIMEOUT;
        }
        CpuPause();
    }

    TimerMdelay(2);
    StdOutPrintf("hda: controller ready (GCTL=0x%08X)\n", HdaRead(HDA_REG_GCTL));
    return SUCCESS;
}


/* ============================================================================
* CORB / RIRB / DPB allocation
* ========================================================================== */
STATIC INT HdaAllocRings(VOID) {
    UINT64 PhysAddr;

    /* CORB: 256 entries × 4 bytes = 1024 bytes, 64-byte aligned */
    PhysAddr = PhysAllocAllocateAlignedBelow(PhysAllocGet(), 1, 64,
                                             0x100000000ULL, (VOID **)&GHda.Corb);
    if (!PhysAddr) return NO_MEMORY;
    GHda.CorbPhys = PhysAddr;
    MemSet(GHda.Corb, 0, HDA_CORB_SIZE * 4);

    /* RIRB */
    PhysAddr = PhysAllocAllocateAlignedBelow(PhysAllocGet(), 1, 64,
                                             0x100000000ULL, (VOID **)&GHda.Rirb);
    if (!PhysAddr) return NO_MEMORY;
    GHda.RirbPhys = PhysAddr;
    MemSet(GHda.Rirb, 0, HDA_RIRB_SIZE * 4);

    /* DMA position buffer (2 × UINT32) */
    PhysAddr = PhysAllocAllocateAlignedBelow(PhysAllocGet(), 1, 64,
                                             0x100000000ULL, (VOID **)&GHda.Dpib);
    if (!PhysAddr) return NO_MEMORY;
    GHda.DpibPhys = PhysAddr;
    MemSet(GHda.Dpib, 0, 8);

    /* BDL (1 entry) */
    PhysAddr = PhysAllocAllocateAlignedBelow(PhysAllocGet(), 1, 64,
                                             0x100000000ULL, (VOID **)&GHda.Bdl);
    if (!PhysAddr) return NO_MEMORY;
    GHda.BdlPhys = PhysAddr;
    MemSet(GHda.Bdl, 0, HDA_BDL_ENTRIES * HDA_BDL_ENTRY_SIZE);

    /* DMA buffer (must be below 4 GB for HDA 32-bit DMA) */
    PhysAddr = PhysAllocAllocateAlignedBelow(PhysAllocGet(),
                                             HDA_DMA_BUF_SIZE / PAGE_SIZE,
                                             PAGE_SIZE,
                                             0x100000000ULL, (VOID **)&GHda.DmaBuf);
    if (!PhysAddr) return NO_MEMORY;
    GHda.DmaBufPhys = PhysAddr;
    MemSet(GHda.DmaBuf, 0, HDA_DMA_BUF_SIZE);

    /* SPSC ring */
    GHda.Ring = (UINT8 *)MemoryAllocate(HDA_RING_SIZE);
    if (!GHda.Ring) return NO_MEMORY;
    MemSet(GHda.Ring, 0, HDA_RING_SIZE);

    /* Program CORB/RIRB base */
    HdaWrite(HDA_REG_CORBLBASE, (UINT32)GHda.CorbPhys);
    HdaWrite(HDA_REG_CORBUBASE, (UINT32)(GHda.CorbPhys >> 32));
    HdaWrite(HDA_REG_RIRBLBASE, (UINT32)GHda.RirbPhys);
    HdaWrite(HDA_REG_RIRBUBASE, (UINT32)(GHda.RirbPhys >> 32));
    HdaWrite(HDA_REG_DPIBLBASE, (UINT32)GHda.DpibPhys);
    HdaWrite(HDA_REG_DPIBUBASE, (UINT32)(GHda.DpibPhys >> 32));

    /* CORB size: 256 entries = 0x40 (log2 = 6, encoded as (6-1)<<1 = 0x0A) */
    HdaWrite8(HDA_REG_CORBSIZE, 0x0A);
    HdaWrite8(HDA_REG_RIRBSIZE, 0x0A);

    return SUCCESS;
}

STATIC INLINE UINT8 HdaGetOutSdIdx(VOID) {
    return (HdaRead16(HDA_REG_GCAP) >> 8) & 0x0F;
}

/* ============================================================================
* Stream 0 setup (playback)
* ========================================================================== */
STATIC VOID HdaSetupStream0(VOID) {
    UINT8 Sd = HdaGetOutSdIdx();

    HdaSdWrite(Sd, HDA_SD_CTL, HDA_SD_CTL_RESET);
    TimerUdelay(100);
    HdaSdWrite(Sd, HDA_SD_CTL, 0);
    TimerUdelay(100);

    MmioWrite8((UINT8*)GHda.Mmio + HDA_REG_SD_BASE + Sd * HDA_REG_SD_STRIDE + HDA_SD_STS, 0x1C);

    /* Format: 48 kHz, 16-bit, stereo */
    HdaSdWrite16(Sd, HDA_SD_FORMAT, 0x0011);

    /* CBL и LVI */
    HdaSdWrite(Sd, HDA_SD_CBL, HDA_DMA_BUF_SIZE);
    HdaSdWrite16(Sd, HDA_SD_LVI, HDA_BDL_ENTRIES - 1);

    /* BDL pointer */
    HdaSdWrite(Sd, HDA_SD_BDLPL, (UINT32)GHda.BdlPhys);
    HdaSdWrite(Sd, HDA_SD_BDLPU, (UINT32)(GHda.BdlPhys >> 32));

    HdaBdlEntry *E = (HdaBdlEntry*)GHda.Bdl;
    E->Addr   = GHda.DmaBufPhys;
    E->Length = HDA_DMA_BUF_SIZE;
    E->Flags  = 0x01; /* bit 0 = IOC */

    /* Stream tag = 1 (bits 23:20) */
    HdaSdWrite(Sd, HDA_SD_CTL, (1u << 20));
}

/* ============================================================================
* Ring buffer (SPSC, same pattern as AC'97)
* ========================================================================== */
STATIC INLINE UINT32 HdaRingUsed(VOID) {
    UINT32 H = __atomic_load_n(&GHda.RingHead, __ATOMIC_ACQUIRE);
    UINT32 T = __atomic_load_n(&GHda.RingTail, __ATOMIC_ACQUIRE);
    return (H - T) & HDA_RING_MASK;
}
STATIC INLINE UINT32 HdaRingFree(VOID) {
    return HDA_RING_SIZE - 1 - HdaRingUsed();
}
STATIC INLINE UINT32 HdaRingWrite(CONST UINT8 *Src, UINT32 Len) {
    UINT32 H = GHda.RingHead;
    UINT32 T = __atomic_load_n(&GHda.RingTail, __ATOMIC_ACQUIRE);
    UINT32 Free = (T - H - 1) & HDA_RING_MASK;
    if (Len > Free) Len = Free;
    if (Len == 0) return 0;
    UINT32 First = HDA_RING_SIZE - (H & HDA_RING_MASK);
    if (First > Len) First = Len;
    MemCpy(GHda.Ring + (H & HDA_RING_MASK), Src, First);
    MemCpy(GHda.Ring, Src + First, Len - First);
    __atomic_store_n(&GHda.RingHead, (H + Len) & HDA_RING_MASK, __ATOMIC_RELEASE);
    return Len;
}
STATIC INLINE UINT32 HdaRingRead(UINT8 *Dst, UINT32 Len) {
    UINT32 T = GHda.RingTail;
    UINT32 H = __atomic_load_n(&GHda.RingHead, __ATOMIC_ACQUIRE);
    UINT32 Used = (H - T) & HDA_RING_MASK;
    if (Len > Used) Len = Used;
    if (Len == 0) return 0;
    UINT32 First = HDA_RING_SIZE - (T & HDA_RING_MASK);
    if (First > Len) First = Len;
    MemCpy(Dst, GHda.Ring + (T & HDA_RING_MASK), First);
    MemCpy(Dst + First, GHda.Ring, Len - First);
    __atomic_store_n(&GHda.RingTail, (T + Len) & HDA_RING_MASK, __ATOMIC_RELEASE);
    return Len;
}

/* ============================================================================
* Feed DMA buffer from ring (called from IRQ)
* ========================================================================== */
STATIC VOID HdaFeed(VOID) {
    if (!GHda.Opened) return;
    
    /* Cast UINT32* to UINT8* because HdaRingRead works with byte arrays */
    UINT32 Got = HdaRingRead((UINT8 *)GHda.DmaBuf, HDA_DMA_BUF_SIZE);
    
    if (Got < HDA_DMA_BUF_SIZE) {
        MemSet((UINT8 *)GHda.DmaBuf + Got, 0, HDA_DMA_BUF_SIZE - Got);
        GHda.Underruns++;
    }
    GHda.BytesScheduled += HDA_DMA_BUF_SIZE;
    GHda.BytesPlayed = GHda.BytesScheduled - HdaRingUsed();
    GHda.IrqCount++;
}

/* ============================================================================
* IRQ handler
* ========================================================================== */
VOID HdaIrqHandler(VOID) {
    UINT32 IntSts = HdaRead(HDA_REG_INTSTS);
    UINT8 Sd = HdaGetOutSdIdx();

    if (IntSts & (1u << Sd)) {
        HdaFeed();
        MmioWrite8((UINT8*)GHda.Mmio + HDA_REG_SD_BASE + Sd * HDA_REG_SD_STRIDE + HDA_SD_STS, (1u << 2));
    }
    if (HdaRirbHasResponse()) {
        while (HdaRirbHasResponse()) HdaRirbRead();
    }
    HalIrqEoi();
}

EXTERN(VOID, HdaIrqStub(VOID));

/* ============================================================================
* Open / Close / Write
* ========================================================================== */
STATIC INT HdaOpen(VOID) {
    if (!GHdaReady) return NOT_READY;
    UINTPTR F = SpinLockAcquireIrq(&GHda.Lock);
    if (GHda.Opened) {
        SpinLockReleaseIrq(&GHda.Lock, F);
        return BUSY;
    }
    GHda.RingHead = 0;
    GHda.RingTail = 0;
    GHda.BytesPlayed = 0;
    GHda.BytesScheduled = 0;
    GHda.Underruns = 0;

    HdaCorbReset();
    HdaRirbReset();

    if (GHda.FirstCodecAddr != 0xFF) {
        HdaInitCodec(GHda.FirstCodecAddr);
    }

    HdaSetupStream0();

    UINT8 Sd = HdaGetOutSdIdx();
    HdaWrite(HDA_REG_INTCTL, HdaRead(HDA_REG_INTCTL) | (1u << 31) | (1u << Sd));

    HdaCorbStart();
    HdaRirbStart();

    UINT32 Ctl = HdaSdRead(Sd, HDA_SD_CTL);
    HdaSdWrite(Sd, HDA_SD_CTL, Ctl | HDA_SD_CTL_RUN | (1u << 2));

    GHda.Opened  = TRUE;
    GHda.Running = TRUE;
    SpinLockReleaseIrq(&GHda.Lock, F);
    return SUCCESS;
}

STATIC VOID HdaClose(VOID) {
    if (!GHdaReady) return;
    UINTPTR F = SpinLockAcquireIrq(&GHda.Lock);
    if (!GHda.Opened) {
        SpinLockReleaseIrq(&GHda.Lock, F);
        return;
    }
    UINT8 Sd = HdaGetOutSdIdx();
    HdaSdWrite(Sd, HDA_SD_CTL, 0);
    HdaWrite(HDA_REG_INTCTL, HdaRead(HDA_REG_INTCTL) & ~(1u << Sd));
    HdaCorbStop();
    HdaRirbStop();
    GHda.Opened  = FALSE;
    GHda.Running = FALSE;
    SpinLockReleaseIrq(&GHda.Lock, F);
}

STATIC INT HdaAudioWrite(CONST VOID *Data, USIZE Size, USIZE *Written) {
    if (!GHdaReady) return NOT_READY;
    if (!GHda.Opened) {
        INT Rc = HdaOpen();
        if (Rc != SUCCESS) return Rc;
    }
    if (!Data || Size == 0) { if (Written) *Written = 0; return SUCCESS; }
    if (Size & 3) Size &= ~3UL;
    UINT32 Total = 0;
    while (Total < Size) {
        UINT32 Chunk = (UINT32)MIN((USIZE)(HDA_RING_SIZE / 4), Size - Total);
        UINT32 W = HdaRingWrite((CONST UINT8*)Data + Total, Chunk);
        Total += W;
        if (W == 0) {
            TimerSleep(1);
        }
    }
    if (Written) *Written = Total;
    return SUCCESS;
}


STATIC UINT32 HdaGetFree(VOID) { return HdaRingFree(); }
STATIC UINT64 HdaGetPosition(VOID) { return GHda.BytesPlayed; }

STATIC VOID HdaSetVolume(UINT32 Percent) {
    if (Percent > 100) Percent = 100;
    GHda.VolumePercent = Percent;
    /* HDA volume is per-widget; we skip dynamic reprogramming for now.
     * The pin was set to max gain (0x7F) at init. A real driver would
     * re-send SET_AMP_GAIN_MUTE on the pin with scaled gain. */
}
STATIC UINT32 HdaGetVolume(VOID) { return GHda.VolumePercent; }

/* ============================================================================
* AudioBackend for Audio HAL
* ========================================================================== */
STATIC CONST AudioBackend GHdaAudioBackend = {
    .Name        = "hda",
    .Open        = HdaOpen,
    .Close       = HdaClose,
    .Write       = HdaAudioWrite,
    .GetFree     = HdaGetFree,
    .SetVolume   = HdaSetVolume,
    .GetVolume   = HdaGetVolume,
    .GetPosition = HdaGetPosition,
};

/* ============================================================================
* SysDevice
* ========================================================================== */
STATIC SysDevice *HdaRegisterSysDevice(VOID) {
    SysDevice *Existing = SysDeviceFind("HDA");
    if (Existing) return Existing;
    SysDevice *Parent = PciGetSysDevice();
    if (!Parent) Parent = SysDeviceGetRoot();
    if (!Parent) return NULLPTR;
    SysDevice *Dev = SysDeviceCreate(Parent, "HDA",
                                     "Intel High Definition Audio",
                                     SYSDEV_TYPE_SOUND);
    if (!Dev) return NULLPTR;
    SysDeviceAddResource(Dev, SYSDEV_RES_MMIO, GHda.MmioPhys, GHda.MmioSize);
    SysDeviceSetPropHex(Dev, "mmio_phys", GHda.MmioPhys);
    SysDeviceSetPropU32(Dev, "vendor", GHda.Pci->VendorId);
    SysDeviceSetPropU32(Dev, "device", GHda.Pci->DeviceId);
    SysDeviceSetPropU32(Dev, "codec_mask", GHda.CodecMask);
    SysDeviceSetPropU32(Dev, "first_codec", GHda.FirstCodecAddr);
    SysDeviceSetPropU32(Dev, "rate", AUDIO_RATE_HZ);
    SysDeviceSetPropU32(Dev, "channels", AUDIO_CHANNELS);
    SysDeviceSetPropU32(Dev, "dma_buf_size", HDA_DMA_BUF_SIZE);
    SysDeviceSetPropU32(Dev, "ring_size", HDA_RING_SIZE);
    SysDeviceSetPropU32(Dev, "vector", GHda.Vector);
    SysDeviceSetPropU32(Dev, "gsi", GHda.Gsi);
    if (GHda.Driver) SysDeviceBindDriver(Dev, GHda.Driver);
    else             SysDeviceSetState(Dev, SYSDEV_STATE_ENABLED);
    return Dev;
}

/* ============================================================================
* Probe / Attach
* ========================================================================== */
STATIC BOOL HdaProbe(PciDevice *Dev) {
    if (!Dev) return FALSE;
    if (Dev->ClassCode != HDA_CLASS_MULTIMEDIA) return FALSE;
    if (Dev->SubClass != HDA_SUBCLASS_AUDIO) return FALSE;
    if (Dev->ProgIf != HDA_PROGIF_HDA) return FALSE;
    /* BAR0 must be MMIO (type 0 or 1) */
    if (Dev->BarTypes[0] != 0 && Dev->BarTypes[0] != 1) return FALSE;
    if (Dev->Bars[0] == 0) return FALSE;
    switch (Dev->VendorId) {
        case HDA_VENDOR_INTEL:
        case HDA_VENDOR_AMD:
        case HDA_VENDOR_NVIDIA:
        case HDA_VENDOR_VIA:
        case HDA_VENDOR_REALTEK:
            return TRUE;
        default:
            /* Accept unknown vendors if class matches — many OEMs rebrand */
            return TRUE;
    }
}

STATIC INT HdaAttach(PciDevice *Dev) {
    if (GHdaReady) return ALREADY_EXISTS;
    MemSet(&GHda, 0, sizeof(GHda));
    SpinLockInit(&GHda.Lock);
    GHda.Pci = Dev;
    PciEnable(Dev);
    PciEnableBusmaster(Dev);
    PciEnableMemorySpace(Dev);

    GHda.MmioPhys = Dev->Bars[0] & ~0xFULL;
    GHda.MmioSize = (UINT32)Dev->BarSizes[0];
    if (GHda.MmioSize == 0) GHda.MmioSize = 0x4000;  /* safe default 16 KB */
    GHda.Mmio = (VOID*)PhysToVirt(GHda.MmioPhys);
    if (!GHda.Mmio) return NO_MEMORY;

    StdOutPrintf("hda: MMIO at 0x%llX (%u bytes)\n", GHda.MmioPhys, GHda.MmioSize);

    /* Controller reset */
    INT Rc = HdaControllerReset();
    if (Rc != SUCCESS) return Rc;

    /* Allocate rings */
    Rc = HdaAllocRings();
    if (Rc != SUCCESS) return Rc;

    /* Discover codecs */
    HdaDiscoverCodecs();
    if (GHda.FirstCodecAddr == 0xFF) {
        StdErrPrintf("hda: no codecs found\n");
        return NOT_FOUND;
    }

    /* Init first codec */
    Rc = HdaInitCodec(GHda.FirstCodecAddr);
    if (Rc != SUCCESS) {
        StdWarnPrintf("hda: codec init failed (%d), continuing\n", Rc);
    }

    /* Default volume */
    GHda.VolumePercent = 80;

    /* IRQ routing */
    GHda.Irq = Dev->InterruptLine;
    if (GHda.Irq == 0 || GHda.Irq == 0xFF) {
        StdWarnPrintf("hda: no IRQ line\n");
    } else {
        UINT32 Flags = HAL_IRQ_FLAG_LEVEL_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_LOW;
        if (HalIrqResolve(GHda.Irq, &GHda.Gsi, &Flags) != SUCCESS) {
            GHda.Gsi = GHda.Irq;
        }
        GHda.Vector = 0x71;  /* free vector, above AC'97's 0x70 */
        HalIrqInstallHandler(GHda.Vector, (VOID(*)())HdaIrqStub, 0);
        HalIrqRoute(GHda.Gsi, GHda.Vector, HalIrqGetLocalApicId(), Flags);
        HalIrqUnmask(GHda.Gsi);
    }

    /* Register */
    GHda.Driver = KDriverGenerateStruct("HDA", DCL1, TRUE, &GHda, NULLPTR);
    if (GHda.Driver) KDriverRegister(GHda.Driver);
    HdaRegisterSysDevice();
    AudioRegisterBackend(&GHdaAudioBackend);

    GHdaReady = TRUE;
    StdOutPrintf("hda: attached (%04X:%04X mmio=0x%llX irq=%u codec=%u)\n",
                 Dev->VendorId, Dev->DeviceId, GHda.MmioPhys,
                 GHda.Irq, GHda.FirstCodecAddr);
    return SUCCESS;
}

INT HdaInit(VOID) {
    if (GHdaReady) return SUCCESS;
    for (PciDevice *D = PciGetFirst(); D; D = PciGetNext(D)) {
        if (HdaProbe(D)) {
            INT Rc = HdaAttach(D);
            if (Rc == SUCCESS) return SUCCESS;
            StdErrPrintf("hda: attach failed (%d)\n", Rc);
        }
    }
    return NOT_FOUND;
}

BOOL HdaIsReady(VOID) { return GHdaReady; }

/* ============================================================================
* Beep (test tone)
* ========================================================================== */
INT HdaBeep(UINT32 FreqHz, UINT32 DurationMs) {
    if (!GHdaReady) return NOT_READY;
    CONST UINT32 Rate = AUDIO_RATE_HZ;
    UINT32 Frames = (Rate * DurationMs) / 1000;
    if (Frames == 0) return SUCCESS;
    UINT32 Period = Rate / FreqHz;
    if (Period < 2) Period = 2;
    INT32 *Buf = (INT32*)MemoryAllocate(Frames * 4);
    if (!Buf) return NO_MEMORY;
    INT16 High = 8000, Low = -8000;
    for (UINT32 I = 0; I < Frames; I++) {
        INT16 S = ((I % Period) < (Period / 2)) ? High : Low;
        Buf[I] = ((UINT32)(UINT16)S) | ((UINT32)(UINT16)S << 16);
    }
    if (!GHda.Opened) HdaOpen();
    USIZE Written = 0;
    HdaAudioWrite(Buf, Frames * 4, &Written);
    MemoryFree(Buf);
    return SUCCESS;
}