#include <Drivers/Audio/Ac97.h>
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
#include <Hal/Irq.h>
#include <KDriver.h>
#include <Asm/Cpu.h>
#include <Asm/Io.h>
#include <Asm/Mmio.h>
#include <Return.h>
#include <Audio.h>

/* ============================================================================
* NAM registers (Native Audio Mixer, BAR0)
* ========================================================================== */
#define AC97_NAM_RESET              0x00
#define AC97_NAM_MASTER_VOL         0x02
#define AC97_NAM_HP_VOL             0x04
#define AC97_NAM_MONO_VOL           0x06
#define AC97_NAM_PC_BEEP_VOL        0x0A
#define AC97_NAM_PHONE_VOL          0x0C
#define AC97_NAM_MIC_VOL            0x0E
#define AC97_NAM_LINE_IN_VOL        0x10
#define AC97_NAM_CD_VOL             0x12
#define AC97_NAM_VIDEO_VOL          0x14
#define AC97_NAM_AUX_VOL            0x16
#define AC97_NAM_PCM_OUT_VOL        0x18
#define AC97_NAM_REC_SELECT         0x1A
#define AC97_NAM_REC_GAIN           0x1C
#define AC97_NAM_REC_GAIN_MIC       0x1E
#define AC97_NAM_GENERAL_PURPOSE    0x20
#define AC97_NAM_3D_CONTROL         0x22
#define AC97_NAM_POWERDOWN          0x26
#define AC97_NAM_EXT_AUDIO_ID       0x28
#define AC97_NAM_EXT_AUDIO_CTRL     0x2A
#define AC97_NAM_PCM_DAC_RATE       0x2C
#define AC97_NAM_PCM_ADC_RATE       0x32
#define AC97_NAM_MIC_RATE           0x34

/* Volume: bits 15=mute, 13:8=left, 5:0=right. 0=max, 0x3F=min. */
#define AC97_VOL_MUTE               (1u << 15)
#define AC97_VOL_LEFT_SHIFT         8
#define AC97_VOL_RIGHT_SHIFT        0
#define AC97_VOL_MIN                0x3F
#define AC97_VOL_MAX                0x00

/* Powerdown bits: 0=ADC, 1=DAC, 2=analog, 3=digital, 4=aclink */
#define AC97_POWER_ALL_ON           0x0000
#define AC97_POWER_ALL_OFF          0x000F

/* ============================================================================
* NABM registers (Native Audio Bus Master, BAR1)
* ========================================================================== */
#define AC97_NABM_PCM_IN            0x00
#define AC97_NABM_PCM_OUT           0x10
#define AC97_NABM_MIC_IN            0x20
#define AC97_NABM_GLOBAL_CNTRL      0x2C
#define AC97_NABM_GLOBAL_STATUS     0x30

/* Channel-relative */
#define AC97_REG_BDBAR              0x00  /* 4 bytes, phys */
#define AC97_REG_CIV                0x04  /* 1 byte */
#define AC97_REG_LVI                0x05  /* 1 byte */
#define AC97_REG_SR                 0x06  /* 2 bytes */
#define AC97_REG_PICB               0x08  /* 2 bytes (lower half of 4-byte reg) */
#define AC97_REG_PIV                0x0A  /* 1 byte */
#define AC97_REG_CR                 0x0B  /* 1 byte */

/* Status Register (SR) bits */
#define AC97_SR_DCH                 (1u << 0)  /* DMA controller halted */
#define AC97_SR_CELV                (1u << 1)  /* current equals last valid */
#define AC97_SR_BCIS                (1u << 2)  /* buffer completion int status (W1C) */
#define AC97_SR_LVBCI               (1u << 3)  /* last valid buffer completion int (W1C) */
#define AC97_SR_FIFOERR             (1u << 4)  /* FIFO error (W1C) */
#define AC97_SR_DMAERR              (1u << 5)  /* DMA error (W1C) */

/* Control Register (CR) bits */
#define AC97_CR_RPBM                (1u << 0)  /* run/pause bus master */
#define AC97_CR_RR                  (1u << 1)  /* reset registers */
#define AC97_CR_LVBIE               (1u << 2)  /* last valid buffer int enable */
#define AC97_CR_IOCE                (1u << 3)  /* interrupt on completion enable */
#define AC97_CR_FEIE                (1u << 4)  /* FIFO error int enable */
#define AC97_CR_DEIE                (1u << 5)  /* DMA error int enable */

/* Global Control (0x2C) */
#define AC97_GLOB_CNT_GIE           (1u << 0)  /* global interrupt enable */
#define AC97_GLOB_CNT_COLD_RST      (1u << 1)
#define AC97_GLOB_CNT_WARM_RST      (1u << 2)

/* Global Status (0x30) */
#define AC97_GLOB_STS_PCM_IN_INT    (1u << 8)
#define AC97_GLOB_STS_PCM_OUT_INT   (1u << 9)
#define AC97_GLOB_STS_MIC_IN_INT    (1u << 10)

/* ============================================================================
* BDL / PCM constants
* ========================================================================== */
/* Buffer Descriptor List — массив 32-байтных дескрипторов. */
typedef struct {
    UINT32 Addr;       /* физический адрес */
    UINT16 Length;     /* размер в байтах, кратен 4 */
    UINT16 Flags;      /* bit15 = IOC */
} ATTRIBUTE(packed) Ac97BdlEntry;

#define AC97_BDL_COUNT      256
#define AC97_BDL_SIZE       (sizeof(Ac97BdlEntry) * AC97_BDL_COUNT)
#define AC97_BDL_PAGE_SIZE  ((AC97_BDL_SIZE + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))
#define AC97_BUFFER_COUNT   256
#define AC97_BUFFER_SIZE    512         /* bytes per entry; multiple of 4 */
#define AC97_BUFFER_TOTAL   (AC97_BUFFER_COUNT * AC97_BUFFER_SIZE)
#define AC97_RING_SIZE      65536       /* 64 KB SPSC ring */
#define AC97_RING_MASK      (AC97_RING_SIZE - 1)

/* ============================================================================
* State
* ========================================================================== */
typedef struct {
    /* PCI */
    PciDevice *Pci;
    UINT16     IoBase;              /* BAR1 (NABM) — I/O ports (if IO) */
    BOOL       NabmIsMmio;          /* TRUE if BAR1 is MMIO */
    VOID      *NabmMmioBase;        /* MMIO base for BAR1 (if MMIO) */
    BOOL       MmioNam;             /* BAR0 type: true = MMIO, false = I/O */
    VOID      *NamVirt;             /* if MMIO */
    UINT16     NamIo;               /* if I/O */
    /* BDL / DMA buffer */
    Ac97BdlEntry *BdlVirt;
    UINT64        BdlPhys;
    VOID         *BufVirt;
    UINT64        BufPhys;
    /* SPSC ring */
    UINT8        *Ring;
    VOLATILE UINT32 RingHead;       /* producer index (AudioWrite) */
    VOLATILE UINT32 RingTail;       /* consumer index (Ac97Feed, IRQ) */
    VOLATILE UINT32 RingHigh;       /* high-water mark for diagnostics */
    /* Playback state */
    VOLATILE BOOL  Running;
    VOLATILE BOOL  Opened;
    VOLATILE UINT64 BytesPlayed;
    VOLATILE UINT64 BytesScheduled;
    VOLATILE UINT32 Underruns;
    /* Volume (0..100) */
    VOLATILE UINT32 VolumePercent;
    /* IRQ */
    UINT8          Irq;
    UINT32         Gsi;
    UINT8          Vector;
    VOLATILE UINT32 IrqCount;
    SpinLock       Lock;
    KDriver       *Driver;
    SysDevice     *SysDev;
} Ac97State;

STATIC Ac97State GAc97 = {0};
STATIC BOOL      GAc97Ready = FALSE;

/* ============================================================================
* NAM access — I/O or MMIO, word-sized
* ========================================================================== */
STATIC INLINE UINT16 Ac97NamRead(UINT16 Reg) {
    UINT16 V;
    if (GAc97.MmioNam && GAc97.NamVirt) {
        V = *(VOLATILE UINT16 *)((UINT8 *)GAc97.NamVirt + Reg);
    } else {
        V = Inw(GAc97.NamIo + Reg);
    }
    return V;
}

STATIC INLINE VOID Ac97NamWrite(UINT16 Reg, UINT16 Value) {
    if (GAc97.MmioNam && GAc97.NamVirt) {
        *(VOLATILE UINT16 *)((UINT8 *)GAc97.NamVirt + Reg) = Value;
    } else {
        Outw(GAc97.NamIo + Reg, Value);
    }
}

/* ============================================================================
* NABM access — universal (I/O or MMIO)
* ========================================================================== */
STATIC INLINE UINT8 Ac97NabmRead8(UINT16 Reg) {
    if (GAc97.NabmIsMmio && GAc97.NabmMmioBase) {
        return *(VOLATILE UINT8 *)((UINT8 *)GAc97.NabmMmioBase + Reg);
    } else {
        return Inb(GAc97.IoBase + Reg);
    }
}

STATIC INLINE UINT16 Ac97NabmRead16(UINT16 Reg) {
    if (GAc97.NabmIsMmio && GAc97.NabmMmioBase) {
        return *(VOLATILE UINT16 *)((UINT8 *)GAc97.NabmMmioBase + Reg);
    } else {
        return Inw(GAc97.IoBase + Reg);
    }
}

STATIC INLINE UINT32 Ac97NabmRead32(UINT16 Reg) {
    if (GAc97.NabmIsMmio && GAc97.NabmMmioBase) {
        return *(VOLATILE UINT32 *)((UINT8 *)GAc97.NabmMmioBase + Reg);
    } else {
        return Inl(GAc97.IoBase + Reg);
    }
}

STATIC INLINE VOID Ac97NabmWrite8(UINT16 Reg, UINT8 Value) {
    if (GAc97.NabmIsMmio && GAc97.NabmMmioBase) {
        *(VOLATILE UINT8 *)((UINT8 *)GAc97.NabmMmioBase + Reg) = Value;
    } else {
        Outb(GAc97.IoBase + Reg, Value);
    }
}

STATIC INLINE VOID Ac97NabmWrite16(UINT16 Reg, UINT16 Value) {
    if (GAc97.NabmIsMmio && GAc97.NabmMmioBase) {
        *(VOLATILE UINT16 *)((UINT8 *)GAc97.NabmMmioBase + Reg) = Value;
    } else {
        Outw(GAc97.IoBase + Reg, Value);
    }
}

STATIC INLINE VOID Ac97NabmWrite32(UINT16 Reg, UINT32 Value) {
    if (GAc97.NabmIsMmio && GAc97.NabmMmioBase) {
        *(VOLATILE UINT32 *)((UINT8 *)GAc97.NabmMmioBase + Reg) = Value;
    } else {
        Outl(GAc97.IoBase + Reg, Value);
    }
}

/* ============================================================================
* Volume helpers
* ========================================================================== */
/* 0% -> 0x3F (mute, actually AC97_VOL_MIN), 100% -> 0x00 */
STATIC UINT16 Ac97PercentToVolReg(UINT32 Percent) {
    if (Percent > 100) Percent = 100;
    if (Percent == 0)  return AC97_VOL_MUTE;
    UINT32 Steps = 100 - Percent;              /* 0..99 */
    UINT32 Vol = (Steps * AC97_VOL_MIN) / 99;  /* 0..63 */
    if (Vol > AC97_VOL_MIN) Vol = AC97_VOL_MIN;
    return (UINT16)((Vol << AC97_VOL_LEFT_SHIFT) |
                    (Vol << AC97_VOL_RIGHT_SHIFT));
}

STATIC VOID Ac97ApplyVolume(VOID) {
    UINT16 Master = Ac97PercentToVolReg(GAc97.VolumePercent);
    UINT16 Pcm    = Ac97PercentToVolReg(GAc97.VolumePercent);
    Ac97NamWrite(AC97_NAM_MASTER_VOL, Master);
    Ac97NamWrite(AC97_NAM_PCM_OUT_VOL, Pcm);
}

VOID Ac97SetVolume(UINT32 Percent) {
    if (Percent > 100) Percent = 100;
    GAc97.VolumePercent = Percent;
    Ac97ApplyVolume();
}

UINT32 Ac97GetVolume(VOID) {
    return GAc97.VolumePercent;
}

/* ============================================================================
* Codec bring-up
* ========================================================================== */
STATIC BOOL Ac97CodecReset(VOID) {
    /* Cold reset via NAM_RESET (0x00) write. Per spec, write 0 to
    * trigger codec reset. Some codecs need a read first. */
    Ac97NamRead(AC97_NAM_RESET);
    Ac97NamWrite(AC97_NAM_RESET, 0);
    TimerMdelay(10);
    /* Wait for codec ready: read reset register; some codecs clear
    * it to 0 when ready, some keep a bit set. Try a few times. */
    for (int I = 0; I < 100; I++) {
        UINT16 V = Ac97NamRead(AC97_NAM_RESET);
        if (V == 0) break;
        TimerMdelay(1);
    }
    /* Wake up codec */
    Ac97NamWrite(AC97_NAM_POWERDOWN, AC97_POWER_ALL_ON);
    TimerMdelay(10);
    /* Set PCM DAC rate to 48 kHz. */
    Ac97NamWrite(AC97_NAM_PCM_DAC_RATE, AUDIO_RATE_HZ);
    /* 0 dB on all mixers we care about. */
    Ac97NamWrite(AC97_NAM_MASTER_VOL, 0x0000);
    Ac97NamWrite(AC97_NAM_PCM_OUT_VOL, 0x0000);
    /* Unmute. */
    UINT16 ExtId = Ac97NamRead(AC97_NAM_EXT_AUDIO_ID);
    (VOID)ExtId;
    return TRUE;
}

/* ============================================================================
* BDL management
* ========================================================================== */
STATIC VOID Ac97BdlClear(VOID) {
    MemSet(GAc97.BdlVirt, 0, AC97_BDL_SIZE);
}

STATIC VOID Ac97BdlFillEntry(UINT32 Index) {
    Ac97BdlEntry *E = &GAc97.BdlVirt[Index];
    E->Addr   = (UINT32)(GAc97.BufPhys + Index * AC97_BUFFER_SIZE);
    E->Length = AC97_BUFFER_SIZE;
    E->Flags  = (Index == AC97_BDL_COUNT - 1) ? 0x8000 : 0x0000;
}

STATIC VOID Ac97BdlFillAll(VOID) {
    for (UINT32 I = 0; I < AC97_BDL_COUNT; I++) {
        Ac97BdlFillEntry(I);
    }
}

/* ============================================================================
* Ring: SPSC
* ========================================================================== */
STATIC INLINE UINT32 Ac97RingUsed(VOID) {
    UINT32 H = __atomic_load_n(&GAc97.RingHead, __ATOMIC_ACQUIRE);
    UINT32 T = __atomic_load_n(&GAc97.RingTail, __ATOMIC_ACQUIRE);
    return (H - T) & AC97_RING_MASK;
}

STATIC INLINE UINT32 Ac97RingFree(VOID) {
    return AC97_RING_SIZE - 1 - Ac97RingUsed();
}

STATIC INLINE UINT32 Ac97RingWrite(CONST UINT8 *Src, UINT32 Len) {
    UINT32 H = GAc97.RingHead;
    UINT32 T = __atomic_load_n(&GAc97.RingTail, __ATOMIC_ACQUIRE);
    UINT32 Free = (T - H - 1) & AC97_RING_MASK;
    if (Len > Free) Len = Free;
    if (Len == 0) return 0;
    UINT32 First = AC97_RING_SIZE - (H & AC97_RING_MASK);
    if (First > Len) First = Len;
    MemCpy(GAc97.Ring + (H & AC97_RING_MASK), Src, First);
    MemCpy(GAc97.Ring, Src + First, Len - First);
    __atomic_store_n(&GAc97.RingHead, (H + Len) & AC97_RING_MASK,
                     __ATOMIC_RELEASE);
    UINT32 Used = Ac97RingUsed();
    if (Used > GAc97.RingHigh) GAc97.RingHigh = Used;
    return Len;
}

STATIC INLINE UINT32 Ac97RingRead(UINT8 *Dst, UINT32 Len) {
    UINT32 T = GAc97.RingTail;
    UINT32 H = __atomic_load_n(&GAc97.RingHead, __ATOMIC_ACQUIRE);
    UINT32 Used = (H - T) & AC97_RING_MASK;
    if (Len > Used) Len = Used;
    if (Len == 0) return 0;
    UINT32 First = AC97_RING_SIZE - (T & AC97_RING_MASK);
    if (First > Len) First = Len;
    MemCpy(Dst, GAc97.Ring + (T & AC97_RING_MASK), First);
    MemCpy(Dst + First, GAc97.Ring, Len - First);
    __atomic_store_n(&GAc97.RingTail, (T + Len) & AC97_RING_MASK,
                     __ATOMIC_RELEASE);
    return Len;
}

/* ============================================================================
* IRQ handler — feed BDL from ring
* ========================================================================== */
STATIC VOID Ac97Feed(VOID) {
    if (!GAc97.Opened) return;
    /* Read status and clear. */
    UINT16 Sr = Ac97NabmRead16(AC97_NABM_PCM_OUT + AC97_REG_SR);
    if (Sr & (AC97_SR_FIFOERR | AC97_SR_DMAERR)) {
        /* Recovery: stop, clear, refill BDL, restart. */
        Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_CR, 0);
        Ac97BdlFillAll();
        Ac97NabmWrite32(AC97_NABM_PCM_OUT + AC97_REG_BDBAR,
                        (UINT32)GAc97.BdlPhys);
        Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_LVI,
                       (UINT8)(AC97_BDL_COUNT - 1));
        Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_CR,
                       AC97_CR_RPBM | AC97_CR_IOCE | AC97_CR_LVBIE |
                       AC97_CR_FEIE | AC97_CR_DEIE);
        GAc97.Underruns++;
    }
    if (Sr & (AC97_SR_BCIS | AC97_SR_LVBCI | AC97_SR_FIFOERR |
              AC97_SR_DMAERR)) {
        Ac97NabmWrite16(AC97_NABM_PCM_OUT + AC97_REG_SR, Sr);
    }
    UINT32 Filled = 0;
    for (UINT32 I = 0; I < AC97_BDL_COUNT; I++) {
        UINT32 Got = Ac97RingRead((UINT8 *)GAc97.BufVirt + I * AC97_BUFFER_SIZE,
                                  AC97_BUFFER_SIZE);
        if (Got == 0) {
            MemSet((UINT8 *)GAc97.BufVirt + I * AC97_BUFFER_SIZE,
                   0, AC97_BUFFER_SIZE);
            GAc97.Underruns++;
        }
        Filled += AC97_BUFFER_SIZE;
    }
    GAc97.BytesScheduled += Filled;
    GAc97.BytesPlayed = GAc97.BytesScheduled - Ac97RingUsed();
    GAc97.IrqCount++;
}

VOID Ac97IrqHandler(VOID) {
    UINT16 Gs = Ac97NabmRead16(AC97_NABM_GLOBAL_STATUS);
    if (Gs & AC97_GLOB_STS_PCM_OUT_INT) {
        Ac97Feed();
        Ac97NabmWrite16(AC97_NABM_GLOBAL_STATUS,
                        AC97_GLOB_STS_PCM_OUT_INT);
    }
    HalIrqEoi();
}

/* ============================================================================
* Open / Close / Write
* ========================================================================== */
STATIC INT Ac97Open(VOID) {
    if (!GAc97Ready) return NOT_READY;
    UINTPTR F = SpinLockAcquireIrq(&GAc97.Lock);
    if (GAc97.Opened) {
        SpinLockReleaseIrq(&GAc97.Lock, F);
        return BUSY;
    }
    /* Reset ring. */
    GAc97.RingHead = 0;
    GAc97.RingTail = 0;
    GAc97.RingHigh = 0;
    GAc97.BytesPlayed = 0;
    GAc97.BytesScheduled = 0;
    GAc97.Underruns = 0;
    /* BDL. */
    Ac97BdlClear();
    Ac97BdlFillAll();
    /* Stop and reset the PCM Out channel. */
    Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_CR, AC97_CR_RR);
    for (int I = 0; I < 100; I++) {
        if (!(Ac97NabmRead8(AC97_NABM_PCM_OUT + AC97_REG_CR) & AC97_CR_RR))
            break;
        TimerMdelay(1);
    }
    Ac97NabmWrite32(AC97_NABM_PCM_OUT + AC97_REG_BDBAR,
                    (UINT32)GAc97.BdlPhys);
    Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_LVI,
                   (UINT8)(AC97_BDL_COUNT - 1));
    Ac97NabmWrite16(AC97_NABM_PCM_OUT + AC97_REG_SR,
                    AC97_SR_BCIS | AC97_SR_LVBCI |
                    AC97_SR_FIFOERR | AC97_SR_DMAERR);
    /* Enable global + channel IRQ. */
    Ac97NabmWrite16(AC97_NABM_GLOBAL_CNTRL, AC97_GLOB_CNT_GIE);
    Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_CR,
                   AC97_CR_IOCE | AC97_CR_LVBIE |
                   AC97_CR_FEIE | AC97_CR_DEIE);
    GAc97.Opened  = TRUE;
    GAc97.Running = FALSE;   /* start on first Write */
    SpinLockReleaseIrq(&GAc97.Lock, F);
    return SUCCESS;
}

STATIC VOID Ac97Close(VOID) {
    if (!GAc97Ready) return;
    UINTPTR F = SpinLockAcquireIrq(&GAc97.Lock);
    if (!GAc97.Opened) {
        SpinLockReleaseIrq(&GAc97.Lock, F);
        return;
    }
    Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_CR, 0);
    Ac97NabmWrite16(AC97_NABM_GLOBAL_CNTRL, 0);
    GAc97.Opened  = FALSE;
    GAc97.Running = FALSE;
    SpinLockReleaseIrq(&GAc97.Lock, F);
}

STATIC INT Ac97Write(CONST VOID *Data, USIZE Size, USIZE *Written) {
    if (!GAc97Ready || !GAc97.Opened) return NOT_READY;
    if (!Data || Size == 0) { if (Written) *Written = 0; return SUCCESS; }
    /* Ensure frame-aligned. */
    if (Size & 3) Size &= ~3UL;
    UINT32 Total = 0;
    while (Total < Size) {
        UINT32 Chunk = (UINT32)MIN((USIZE)(AC97_RING_SIZE / 4), Size - Total);
        UINT32 W = Ac97RingWrite((CONST UINT8 *)Data + Total, Chunk);
        Total += W;
        if (W == 0) {
            /* Ring full — wait. */
            if (GAc97.Running) {
                TimerSleep(1);
            } else {
                /* Not running yet — start now. */
                UINTPTR F = SpinLockAcquireIrq(&GAc97.Lock);
                if (!GAc97.Running) {
                    MemSet(GAc97.BufVirt, 0, AC97_BUFFER_TOTAL);
                    Ac97NabmWrite8(AC97_NABM_PCM_OUT + AC97_REG_CR,
                                   AC97_CR_RPBM | AC97_CR_IOCE | AC97_CR_LVBIE |
                                   AC97_CR_FEIE | AC97_CR_DEIE);
                    GAc97.Running = TRUE;
                }
                SpinLockReleaseIrq(&GAc97.Lock, F);
            }
        }
    }
    if (Written) *Written = Total;
    return SUCCESS;
}

STATIC UINT32 Ac97GetFree(VOID) {
    return Ac97RingFree();
}

STATIC UINT64 Ac97GetPosition(VOID) {
    return GAc97.BytesPlayed;
}

/* ============================================================================
* IRQ routing
* ========================================================================== */
EXTERN(VOID, Ac97IrqStub(VOID));
STATIC INT Ac97RouteIrq(VOID) {
    if (!GAc97.Pci) return NOT_FOUND;
    GAc97.Irq = GAc97.Pci->InterruptLine;
    if (GAc97.Irq == 0 || GAc97.Irq == 0xFF) {
        StdWarnPrintf("ac97: no IRQ line (INTx disabled?)\n");
        return NOT_FOUND;
    }
    UINT32 Flags = HAL_IRQ_FLAG_LEVEL_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_LOW;
    if (HalIrqResolve(GAc97.Irq, &GAc97.Gsi, &Flags) != SUCCESS) {
        GAc97.Gsi = GAc97.Irq;
    }
    GAc97.Vector = 0x70;   /* free vector; see Idt.h for used ones */
    HalIrqInstallHandler(GAc97.Vector, (VOID (*)())Ac97IrqStub, 0);
    HalIrqRoute(GAc97.Gsi, GAc97.Vector, HalIrqGetLocalApicId(), Flags);
    HalIrqUnmask(GAc97.Gsi);
    return SUCCESS;
}

/* ============================================================================
* SysDevice
* ========================================================================== */
STATIC SysDevice *Ac97RegisterSysDevice(VOID) {
    SysDevice *Existing = SysDeviceFind("AC97");
    if (Existing) return Existing;
    SysDevice *Parent = PciGetSysDevice();
    if (!Parent) Parent = SysDeviceGetRoot();
    if (!Parent) return NULLPTR;
    SysDevice *Dev = SysDeviceCreate(Parent, "AC97",
                                     "AC'97 Audio Controller",
                                     SYSDEV_TYPE_SOUND);
    if (!Dev) return NULLPTR;
    if (GAc97.NabmIsMmio) {
        SysDeviceAddResource(Dev, SYSDEV_RES_MMIO,
                             (UINT64)(UINTPTR)GAc97.NabmMmioBase, 0x40);
        SysDeviceSetPropU32(Dev, "nabm_type", 1);
        SysDeviceSetPropHex(Dev, "nabm_mmio",
                            (UINT64)(UINTPTR)GAc97.NabmMmioBase);
    } else {
        SysDeviceAddResource(Dev, SYSDEV_RES_IO, GAc97.IoBase, 0x40);
        SysDeviceSetPropU32(Dev, "nabm_type", 0);
        SysDeviceSetPropU32(Dev, "io_base", GAc97.IoBase);
    }
    SysDeviceSetPropU32(Dev, "bar0_type", GAc97.MmioNam ? 1 : 0);
    SysDeviceSetPropU32(Dev, "rate", AUDIO_RATE_HZ);
    SysDeviceSetPropU32(Dev, "channels", AUDIO_CHANNELS);
    SysDeviceSetPropU32(Dev, "ring_size", AC97_RING_SIZE);
    SysDeviceSetPropU32(Dev, "bdl_entries", AC97_BDL_COUNT);
    SysDeviceSetPropHex(Dev, "bdl_phys", GAc97.BdlPhys);
    SysDeviceSetPropHex(Dev, "buf_phys", GAc97.BufPhys);
    SysDeviceSetPropU32(Dev, "vector", GAc97.Vector);
    SysDeviceSetPropU32(Dev, "gsi", GAc97.Gsi);
    if (GAc97.Driver) SysDeviceBindDriver(Dev, GAc97.Driver);
    else              SysDeviceSetState(Dev, SYSDEV_STATE_ENABLED);
    return Dev;
}

/* ============================================================================
* Backend for Audio HAL
* ========================================================================== */
STATIC CONST AudioBackend GAc97AudioBackend = {
    .Name        = "ac97",
    .Open        = Ac97Open,
    .Close       = Ac97Close,
    .Write       = Ac97Write,
    .GetFree     = Ac97GetFree,
    .SetVolume   = Ac97SetVolume,
    .GetVolume   = Ac97GetVolume,
    .GetPosition = Ac97GetPosition,
};

/* ============================================================================
* Probe / Init
* ========================================================================== */
STATIC BOOL Ac97Probe(PciDevice *Dev) {
    if (!Dev) return FALSE;
    if (Dev->ClassCode != AC97_CLASS_MULTIMEDIA) return FALSE;
    /* Subclass 0x01 = audio, 0x03 = audio device (AC'97 is usually 0x01) */
    if (Dev->SubClass != AC97_SUBCLASS_AUDIO && Dev->SubClass != 0x03) {
        return FALSE;
    }

    if (Dev->BarTypes[0] != 2 || Dev->BarTypes[1] != 2) {
        StdOutPrintf("ac97: skipping non-AC97 audio device (likely Intel HDA, BAR0 type=%u)\n",
                     Dev->BarTypes[0]);
        return FALSE;
    }

    /* Vendor whitelist — QEMU 8086:2415, VirtualBox 8086:2415,
    * VIA 1106:3059, ALi 10B9:5455, SiS 1039:7012, etc. */
    switch (Dev->VendorId) {
        case AC97_VENDOR_INTEL:
        case AC97_VENDOR_ALI:
        case AC97_VENDOR_VIA:
        case AC97_VENDOR_SIS:
        case AC97_VENDOR_NVIDIA:
        case AC97_VENDOR_ATI:
            return TRUE;
        default:
            return FALSE;
    }
}

STATIC INT Ac97Attach(PciDevice *Dev) {
    if (GAc97Ready) return ALREADY_EXISTS;
    MemSet(&GAc97, 0, sizeof(GAc97));
    SpinLockInit(&GAc97.Lock);
    GAc97.Pci = Dev;
    PciEnable(Dev);
    PciEnableBusmaster(Dev);

    /* BAR0 (NAM) — I/O or MMIO. */
    if (Dev->BarTypes[0] == 2) {
        GAc97.MmioNam = FALSE;
        GAc97.NamIo   = (UINT16)(Dev->Bars[0] & 0xFFFC);
    } else if (Dev->BarTypes[0] == 0 || Dev->BarTypes[0] == 1) {
        GAc97.MmioNam = TRUE;
        GAc97.NamVirt = (VOID *)PhysToVirt(Dev->Bars[0] & ~0xFULL);
    } else {
        StdErrPrintf("ac97: BAR0 unsupported type %u\n", Dev->BarTypes[0]);
        return NOT_SUPPORTED;
    }

    /* BAR1 (NABM) — I/O or MMIO. */
    UINT8 NabmBarIdx = 1;
    if (Dev->BarTypes[1] == 0xFF) {
        /* BAR0 was 64-bit MMIO, BAR1 is consumed. NABM is in BAR2. */
        NabmBarIdx = 2;
        StdOutPrintf("ac97: BAR0 is 64-bit, NABM in BAR2\n");
    }

    /* Check if BAR at NabmBarIdx is valid */
    if (Dev->BarTypes[NabmBarIdx] == 2) {
        /* I/O space */
        GAc97.NabmIsMmio = FALSE;
        GAc97.IoBase = (UINT16)(Dev->Bars[NabmBarIdx] & 0xFFFC);
        StdOutPrintf("ac97: NABM in I/O at 0x%X (BAR%u)\n", GAc97.IoBase, NabmBarIdx);
    } else if (Dev->BarTypes[NabmBarIdx] == 0 || Dev->BarTypes[NabmBarIdx] == 1) {
        /* MMIO space */
        UINT64 BarAddr = Dev->Bars[NabmBarIdx] & ~0xFULL;
        if (BarAddr == 0) {
            StdErrPrintf("ac97: BAR%u address is 0, trying next BAR\n", NabmBarIdx);
            /* Try to find a valid BAR in the remaining slots */
            BOOL Found = FALSE;
            for (UINT8 I = NabmBarIdx + 1; I < 6; I++) {
                if (Dev->BarTypes[I] == 2) {
                    GAc97.NabmIsMmio = FALSE;
                    GAc97.IoBase = (UINT16)(Dev->Bars[I] & 0xFFFC);
                    StdOutPrintf("ac97: NABM in I/O at 0x%X (BAR%u)\n", GAc97.IoBase, I);
                    Found = TRUE;
                    break;
                } else if (Dev->BarTypes[I] == 0 || Dev->BarTypes[I] == 1) {
                    BarAddr = Dev->Bars[I] & ~0xFULL;
                    if (BarAddr != 0) {
                        GAc97.NabmIsMmio = TRUE;
                        GAc97.NabmMmioBase = (VOID *)PhysToVirt(BarAddr);
                        StdOutPrintf("ac97: NABM in MMIO at 0x%llX (BAR%u)\n", BarAddr, I);
                        Found = TRUE;
                        break;
                    }
                }
            }
            if (!Found) {
                StdErrPrintf("ac97: no valid BAR for NABM\n");
                /* Dump all BARs for debugging */
                for (UINT8 I = 0; I < 6; I++) {
                    StdErrPrintf("ac97: BAR%u type=%u addr=0x%llX\n",
                                 I, Dev->BarTypes[I], Dev->Bars[I]);
                }
                return NOT_SUPPORTED;
            }
        } else {
            GAc97.NabmIsMmio = TRUE;
            GAc97.NabmMmioBase = (VOID *)PhysToVirt(BarAddr);
            StdOutPrintf("ac97: NABM in MMIO at 0x%llX (BAR%u)\n", BarAddr, NabmBarIdx);
        }
    } else {
        StdErrPrintf("ac97: BAR%u unsupported type %u\n", NabmBarIdx, Dev->BarTypes[NabmBarIdx]);
        return NOT_SUPPORTED;
    }

    /* Allocate BDL — must be physically contiguous and 4-byte aligned. */
    UINT64 BdlPhys = 0;
    UINT32 BdlPages = (AC97_BDL_PAGE_SIZE / PAGE_SIZE) + 1;
    UINT64 BdlStartPhys = PhysAllocAllocateAligned(BdlPages, 0x1000, NULLPTR);
    if (!BdlStartPhys) {
        StdErrPrintf("ac97: cannot allocate BDL\n");
        return NO_MEMORY;
    }
    GAc97.BdlPhys = BdlStartPhys;
    GAc97.BdlVirt = (Ac97BdlEntry *)PhysToVirt(BdlStartPhys);
    MemSet(GAc97.BdlVirt, 0, AC97_BDL_SIZE);
    BdlPhys = BdlStartPhys;
    (VOID)BdlPhys;

    /* Allocate DMA buffer (512 KB) — physically contiguous. */
    UINT32 BufPages = (AC97_BUFFER_TOTAL + PAGE_SIZE - 1) / PAGE_SIZE;
    UINT64 BufStartPhys = PhysAllocAllocateAligned(BufPages, 0x1000, NULLPTR);
    if (!BufStartPhys) {
        StdErrPrintf("ac97: cannot allocate DMA buffer\n");
        PhysAllocFreeRange(PhysAllocGet(), (VOID *)BdlStartPhys, BdlPages);
        return NO_MEMORY;
    }
    GAc97.BufPhys = BufStartPhys;
    GAc97.BufVirt = (VOID *)PhysToVirt(BufStartPhys);
    MemSet(GAc97.BufVirt, 0, AC97_BUFFER_TOTAL);

    /* Allocate ring. */
    GAc97.Ring = (UINT8 *)MemoryAllocate(AC97_RING_SIZE);
    if (!GAc97.Ring) {
        PhysAllocFreeRange(PhysAllocGet(), (VOID *)BdlStartPhys, BdlPages);
        PhysAllocFreeRange(PhysAllocGet(), (VOID *)BufStartPhys, BufPages);
        return NO_MEMORY;
    }
    MemSet(GAc97.Ring, 0, AC97_RING_SIZE);

    /* Reset codec. */
    if (!Ac97CodecReset()) {
        StdErrPrintf("ac97: codec reset failed\n");
        goto fail;
    }

    /* Default volume 80%. */
    GAc97.VolumePercent = 80;
    Ac97ApplyVolume();

    /* IRQ. */
    if (Ac97RouteIrq() != SUCCESS) {
        StdWarnPrintf("ac97: no IRQ, polling disabled — audio may glitch\n");
    }

    /* Register. */
    GAc97.Driver = KDriverGenerateStruct("AC97", DCL1, TRUE, &GAc97, NULLPTR);
    if (GAc97.Driver) KDriverRegister(GAc97.Driver);
    Ac97RegisterSysDevice();
    AudioRegisterBackend(&GAc97AudioBackend);
    GAc97Ready = TRUE;
    StdOutPrintf("ac97: attached (%04X:%04X nabm=%s nam=%s irq=%u)\n",
                 Dev->VendorId, Dev->DeviceId,
                 GAc97.NabmIsMmio ? "mmio" : "io",
                 GAc97.MmioNam ? "mmio" : "io", GAc97.Irq);
    return SUCCESS;

fail:
    if (GAc97.Ring) MemoryFree(GAc97.Ring);
    PhysAllocFreeRange(PhysAllocGet(), (VOID *)BdlStartPhys, BdlPages);
    PhysAllocFreeRange(PhysAllocGet(), (VOID *)BufStartPhys, BufPages);
    GAc97.Ring = NULLPTR;
    GAc97.BdlVirt = NULLPTR;
    GAc97.BufVirt = NULLPTR;
    return DEVICE_ERROR;
}

INT Ac97Init(VOID) {
    if (GAc97Ready) return SUCCESS;
    for (PciDevice *D = PciGetFirst(); D; D = PciGetNext(D)) {
        if (Ac97Probe(D)) {
            INT Rc = Ac97Attach(D);
            if (Rc == SUCCESS) return SUCCESS;
            StdErrPrintf("ac97: attach failed (%d)\n", Rc);
        }
    }
    return NOT_FOUND;
}

BOOL Ac97IsReady(VOID) { return GAc97Ready; }

/* ============================================================================
* Beep (test tone)
* ========================================================================== */
INT Ac97Beep(UINT32 FreqHz, UINT32 DurationMs) {
    if (!GAc97Ready) return NOT_READY;
    CONST UINT32 Rate = AUDIO_RATE_HZ;
    UINT32 Frames = (Rate * DurationMs) / 1000;
    if (Frames == 0) return SUCCESS;
    /* Generate square wave, S16_LE stereo. */
    UINT32 Period = Rate / FreqHz;
    if (Period < 2) Period = 2;
    INT32 *Buf = (INT32 *)MemoryAllocate(Frames * 4);
    if (!Buf) return NO_MEMORY;
    INT16 High = 8000;
    INT16 Low  = -8000;
    for (UINT32 I = 0; I < Frames; I++) {
        INT16 Sample = ((I % Period) < (Period / 2)) ? High : Low;
        Buf[I] = ((UINT32)(UINT16)Sample) |
                 ((UINT32)(UINT16)Sample << 16);
    }
    if (!GAc97.Opened) Ac97Open();
    USIZE Written = 0;
    Ac97Write(Buf, Frames * 4, &Written);
    MemoryFree(Buf);
    return SUCCESS;
}