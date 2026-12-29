#include <Drivers/Usb/Xhci/XhciRegs.h>
#include <Drivers/Usb/Xhci/Xhci.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Allocator.h>
#include <Drivers/Pci.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <Hal/Irq.h>
#include <KDriver.h>
#include <Asm/Io.h>
#include <Return.h>
#include <Mutex.h>

#define XHCI_MAX_HC         4
#define XHCI_RING_TRBS      256     /* one page, last TRB is LINK */
#define XHCI_EVT_TRBS       256
#define XHCI_CMD_TIMEOUT_MS 5000
#define XHCI_RESET_TIMEOUT_MS 1000
#define XHCI_PORT_RESET_MS  1000
#define XHCI_VECTOR_BASE    0x76

/* ==========================================================================
 * Structures
 * ======================================================================= */
typedef struct {
    UINT32   *Virt;
    UINT64    Phys;
    UINT32    Enq;
    UINT32    Cycle;
    UINT32    Count;
    SpinLock  Lock;
} XhciRing;

typedef struct XhciEp {
    XhciRing  Ring;
    UINT8     Dci;
    UINT8     EpType;
    UINT16    MaxPacket;
    UINT8     Interval;
    Urb      *InFlight;          /* single outstanding URB per EP */
    BOOL      Active;
} XhciEp;

typedef struct {
    UINT32     SlotId;
    UINT8      Speed;            /* XHCI_PS_* */
    UINT32    *OutCtx;
    UINT64     OutCtxPhys;
    UINT32    *InCtx;
    UINT64     InCtxPhys;
    VOID      *SetupBuf;         /* 8-byte DMA area for SETUP packets */
    UINT64     SetupPhys;
    XhciEp    *Eps[32];
    UsbDevice *Dev;
} XhciDev;

typedef struct {
    XhciEp    *Ep;
    VOID      *DmaVirt;
    UINT64     DmaPhys;
    UINT32     DmaPages;
    UINT32     DataLen;
    UINT64     SetupTrbPhys;
    UINT64     DataTrbPhys;
    UINT64     StatusTrbPhys;
    BOOL       IsIn;
    BOOL       IsControl;
} XhciUrbInfo;

typedef struct {
    UsbHcd          Base;
    PciDevice      *Pci;
    VOLATILE UINT8 *Cap;
    VOLATILE UINT8 *Op;
    VOLATILE UINT8 *Rt;
    VOLATILE UINT32 *Db;
    UINT32          CtxSize;     /* 32 or 64 */
    UINT32          MaxSlots;
    UINT32          MaxPorts;
    UINT32          MaxIntrs;
    UINT32          MaxScratch;
    BOOL            Ac64;
    BOOL            Ppc;
    /* Command ring */
    XhciRing        Cmd;
    /* Event ring */
    UINT32         *EvtVirt;
    UINT64          EvtPhys;
    UINT32          EvtDeq;
    UINT32          EvtCycle;
    XhciErstEntry  *Erst;
    UINT64          ErstPhys;
    /* Contexts */
    UINT64         *Dcbaa;
    UINT64          DcbaaPhys;
    UINT64         *ScratchArr;
    UINT64          ScratchArrPhys;
    VOID           *ScratchPages[256];
    UINT32          ScratchPagesCount;
    /* Synchronisation */
    Mutex           CmdLock;
    SpinLock        EvtLock;
    VOLATILE BOOL   CmdDone;
    VOLATILE UINT64 CmdDoneTrb;
    VOLATILE UINT32 CmdDoneCode;
    VOLATILE UINT32 CmdDoneSlot;
    XhciDev        *Slots[256];
    KDriver        *Driver;
    SysDevice      *SysDev;
    BOOL            Msi;
    VOLATILE BOOL   RootChange;
} XhciHc;

STATIC XhciHc GXhci[XHCI_MAX_HC];
STATIC UINT32 GXhciCount = 0;

/* ==========================================================================
 * MMIO helpers
 * ======================================================================= */
STATIC INLINE UINT32 Xrd(VOLATILE UINT8 *Base, UINT32 Off) {
    return *(VOLATILE UINT32 *)(Base + Off);
}
STATIC INLINE VOID Xwr(VOLATILE UINT8 *Base, UINT32 Off, UINT32 Val) {
    *(VOLATILE UINT32 *)(Base + Off) = Val;
}
STATIC INLINE UINT64 Xrd64(VOLATILE UINT8 *Base, UINT32 Off) {
    return *(VOLATILE UINT64 *)(Base + Off);
}
STATIC INLINE VOID Xwr64(VOLATILE UINT8 *Base, UINT32 Off, UINT64 Val) {
    *(VOLATILE UINT64 *)(Base + Off) = Val;
}

STATIC VOID XhciTrbWrite(UINT32 *T, UINT64 Param, UINT32 Status, UINT32 Control) {
    T[0] = (UINT32)(Param & 0xFFFFFFFF);
    T[1] = (UINT32)(Param >> 32);
    T[2] = Status;
    T[3] = Control;
}

STATIC UINT32 XhciPortNeutral(UINT32 V) {
    /* Clear W1C change bits; never write PED=1 (that disables the port),
     * never re-trigger PR. Preserve PP, PLS, PIC, LWS, wake enables. */
    return V & ~(XHCI_PORT_CHANGE_BITS | XHCI_PORT_PED |
                 XHCI_PORT_PR | XHCI_PORT_CAS);
}

/* ==========================================================================
 * DMA allocation (physically contiguous, below 4 GB)
 * ======================================================================= */
STATIC VOID *XhciDma(USIZE Bytes, UINT64 *PhysOut) {
    UINT32 Pages = (UINT32)((Bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    if (Pages == 0) Pages = 1;
    VOID *Virt = NULLPTR;
    UINT64 Phys = PhysAllocAllocateAlignedBelow(PhysAllocGet(), Pages,
                                                PAGE_SIZE,
                                                0x100000000ULL, &Virt);
    if (!Phys) return NULLPTR;
    MemSet(Virt, 0, (USIZE)Pages * PAGE_SIZE);
    *PhysOut = Phys;
    return Virt;
}

STATIC VOID XhciDmaFree(VOID *Virt, USIZE Bytes) {
    if (!Virt) return;
    UINT32 Pages = (UINT32)((Bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    if (Pages == 0) Pages = 1;
    PhysAllocFreeRange(PhysAllocGet(), (VOID *)VirtToPhys((UINT64)Virt), Pages);
}

/* ==========================================================================
 * Producer ring push (LINK TRB at last index, toggle cycle on wrap)
 * ======================================================================= */
STATIC UINT32 XRingPush(XhciRing *R, UINT64 Param, UINT32 Status, UINT32 Control) {
    UINT32 Idx = R->Enq;
    XhciTrbWrite(&R->Virt[Idx * 4], Param, Status, Control | R->Cycle);
    R->Enq++;
    if (R->Enq == R->Count - 1) {
        XhciTrbWrite(&R->Virt[(R->Count - 1) * 4],
                     R->Phys, 0,
                     XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TC | R->Cycle);
        R->Enq = 0;
        R->Cycle ^= 1;
    }
    return Idx;
}

STATIC INT XRingInit(XhciRing *R) {
    R->Virt = (UINT32 *)XhciDma(XHCI_RING_TRBS * 16, &R->Phys);
    if (!R->Virt) return NO_MEMORY;
    R->Enq = 0;
    R->Cycle = 1;
    R->Count = XHCI_RING_TRBS;
    SpinLockInit(&R->Lock);
    return SUCCESS;
}

STATIC VOID XRingReset(XhciRing *R) {
    R->Enq = 0;
    R->Cycle = 1;
    MemSet(R->Virt, 0, XHCI_RING_TRBS * 16);
}

/* ==========================================================================
 * Event ring processing
 *
 * Runs in IRQ and in poll context. Completions are collected under the
 * lock and delivered after it is released (callbacks may submit URBs).
 * ======================================================================= */
typedef struct {
    Urb         *U;
    XhciUrbInfo *Info;
    INT          Status;
    UINT32       Actual;
} XhciDone;

STATIC VOID XhciProcessEvents(XhciHc *H) {
    XhciDone Done[16];
    UINT32 NDone = 0;
    BOOL Any = FALSE;

    UINTPTR F = SpinLockAcquireIrq(&H->EvtLock);
    for (;;) {
        UINT32 *T = &H->EvtVirt[H->EvtDeq * 4];
        UINT32 Ctrl = T[3];
        if ((Ctrl & XHCI_TRB_CYCLE) != H->EvtCycle) break;

        UINT32 Type   = (Ctrl >> 10) & 0x3F;
        UINT64 Param  = (UINT64)T[0] | ((UINT64)T[1] << 32);
        UINT32 Status = T[2];
        Any = TRUE;

        switch (Type) {
        case XHCI_TRB_CMD_COMPLETION:
            H->CmdDoneTrb  = Param;
            H->CmdDoneCode = (Status >> 24) & 0xFF;
            H->CmdDoneSlot = (Ctrl >> 24) & 0xFF;
            __sync_synchronize();
            H->CmdDone = TRUE;
            break;

        case XHCI_TRB_TRANSFER_EVENT: {
            UINT32 Slot = (Ctrl >> 24) & 0xFF;
            UINT32 Dci  = (Ctrl >> 16) & 0x1F;
            UINT32 Code = (Status >> 24) & 0xFF;
            UINT32 Residual = Status & 0xFFFFFF;
            XhciDev *Xd = H->Slots[Slot];
            if (!Xd || Dci >= 32 || !Xd->Eps[Dci]) break;
            XhciEp *E = Xd->Eps[Dci];
            Urb *U = E->InFlight;
            if (!U || !U->HcPriv) break;
            XhciUrbInfo *Info = (XhciUrbInfo *)U->HcPriv;
            if (Param != Info->SetupTrbPhys &&
                Param != Info->DataTrbPhys &&
                Param != Info->StatusTrbPhys)
                break;
                
            COMLOG("xhci: xfer slot=%u dci=%u cc=%u resid=%u trb=%llx",
                   Slot, Dci, Code, Residual, (unsigned long long)Param);

            UINT32 Actual;
            if (Param == Info->DataTrbPhys) {
                Actual = (Residual <= Info->DataLen)
                       ? Info->DataLen - Residual : 0;
            } else if (Param == Info->StatusTrbPhys &&
                       Residual > 0 && Residual <= Info->DataLen) {
                Actual = Info->DataLen - Residual;
            } else {
                Actual = Info->DataLen;
            }
            
            INT St;
            if (Code == XHCI_CC_SUCCESS || Code == XHCI_CC_SHORT_PACKET)
                St = USB_STATUS_OK;
            else if (Code == XHCI_CC_STALL)
                St = USB_STATUS_STALL;
            else
                St = USB_STATUS_IOERR;

            E->InFlight = NULLPTR;
            U->HcPriv = NULLPTR;
            if (NDone < 16) {
                Done[NDone].U = U;
                Done[NDone].Info = Info;
                Done[NDone].Status = St;
                Done[NDone].Actual = Actual;
                NDone++;
            }
            break;
        }

        case XHCI_TRB_PORT_STATUS_CHANGE:
            H->RootChange = TRUE;
            break;

        default:
            break;
        }

        H->EvtDeq++;
        if (H->EvtDeq == XHCI_EVT_TRBS) {
            H->EvtDeq = 0;
            H->EvtCycle ^= 1;
        }
    }

    if (Any) {
        Xwr64(H->Rt, XHCI_RT_IR_BASE + XHCI_IR_ERDP,
              H->EvtPhys + (UINT64)H->EvtDeq * 16 | XHCI_ERDP_EHB);
        Xwr(H->Rt, XHCI_RT_IR_BASE + XHCI_IR_IMAN,
            XHCI_IMAN_IE | XHCI_IMAN_IP);
    }
    SpinLockReleaseIrq(&H->EvtLock, F);

    for (UINT32 I = 0; I < NDone; I++) {
        Urb *U = Done[I].U;
        XhciUrbInfo *Info = Done[I].Info;
        if (Info->IsIn && Done[I].Actual > 0 && U->TransferBuffer) {
            MemCpy(U->TransferBuffer, Info->DmaVirt, Done[I].Actual);
        }
        if (Info->DmaVirt)
            XhciDmaFree(Info->DmaVirt, (USIZE)Info->DmaPages * PAGE_SIZE);
        MemoryFree(Info);
        U->Status = Done[I].Status;
        U->ActualLen = Done[I].Actual;
        U->State = URB_STATE_COMPLETE;
        U->Active = FALSE;
        if (U->Complete) U->Complete(U);
    }
}

STATIC VOID XhciPollRootHub(XhciHc *H) {
    if (!H->RootChange) return;
    H->RootChange = FALSE;
    
    for (UINT32 P = 1; P <= H->MaxPorts; P++) {
        UINT32 Off = XHCI_PORTSC(P);
        UINT32 Ps = Xrd(H->Op, Off);
        
        // Clear change bits
        if (Ps & XHCI_PORT_CSC) Xwr(H->Op, Off, XHCI_PORT_CSC);
        if (Ps & XHCI_PORT_PEC) Xwr(H->Op, Off, XHCI_PORT_PEC);
        if (Ps & XHCI_PORT_PRC) Xwr(H->Op, Off, XHCI_PORT_PRC);
        
        BOOL Connected = (Ps & XHCI_PORT_CCS) != 0;
        
        // Find existing device on this port
        UsbDevice *Existing = NULLPTR;
        ListHead *Pos;
        ListForEach(Pos, &H->Base.Devices) {
            UsbDevice *D = ListEntry(Pos, UsbDevice, Node);
            if (D->RootPort == P && D->ParentHub == NULLPTR) {
                Existing = D;
                break;
            }
        }
        
        if (!Connected) {
            if (Existing) {
                UsbLog("xhci: port %u device disconnected\n", P);
                UsbDisconnectDevice(Existing);
            }
            continue;
        }
        
        if (Existing) continue;  // Already enumerated
        
        // New device - wait for stable connection
        TimerMdelay(100);
        Ps = Xrd(H->Op, Off);
        if (!(Ps & XHCI_PORT_CCS)) continue;  // Bounced
        
        // Reset port
        Xwr(H->Op, Off, XhciPortNeutral(Ps) | XHCI_PORT_PR);
        UINT64 Start = TimerTicks();
        while (Xrd(H->Op, Off) & XHCI_PORT_PR) {
            if (TimerTicks() - Start > TimerMsToTicks(1000)) break;
            TimerMdelay(5);
        }
        
        // Clear change bits after reset
        Ps = Xrd(H->Op, Off);
        Xwr(H->Op, Off, XhciPortNeutral(Ps) | XHCI_PORT_CSC | XHCI_PORT_PRC);
        TimerMdelay(20);
        
        Ps = Xrd(H->Op, Off);
        if (!(Ps & XHCI_PORT_PED)) {
            UsbLog("xhci: port %u reset failed\n", P);
            continue;
        }
        
        // Determine speed
        UINT8 Speed = USB_SPEED_FULL;
        UINT32 PortSpeed = (Ps & XHCI_PORT_SPEED_MASK) >> XHCI_PORT_SPEED_SHIFT;
        if (PortSpeed == XHCI_PS_LOW) Speed = USB_SPEED_LOW;
        else if (PortSpeed == XHCI_PS_HIGH) Speed = USB_SPEED_HIGH;
        else if (PortSpeed >= XHCI_PS_SUPER) Speed = USB_SPEED_SUPER;
        
        UsbLog("xhci: port %u device connected (speed %u)\n", P, Speed);
        
        // Create device
        UsbDevice *NewDev = UsbAllocDev(&H->Base, NULLPTR, (UINT8)P, Speed);
        if (!NewDev) continue;
        
        UINTPTR F = SpinLockAcquireIrq(&H->Base.Lock);
        ListAddTail(&H->Base.Devices, &NewDev->Node);
        SpinLockReleaseIrq(&H->Base.Lock, F);
        
        if (UsbEnumerateDevice(NewDev) != SUCCESS) {
            UsbLog("xhci: port %u enumeration failed\n", P);
            UsbFreeDev(NewDev);
        }
    }
}

STATIC VOID XhciPoll(UsbHcd *Base) {
    XhciHc *H = (XhciHc *)Base;
    XhciProcessEvents(H);
    XhciPollRootHub(H);
}

VOID XhciIrqHandler(VOID) {
    for (UINT32 I = 0; I < GXhciCount; I++) {
        XhciHc *H = &GXhci[I];
        if (!H->Base.Initialized) continue;
        XhciProcessEvents(H);
        Xwr(H->Op, XHCI_OP_USBSTS, XHCI_STS_EINT | XHCI_STS_PCD);
    }
    HalIrqEoi();
}

/* ==========================================================================
 * Command ring
 * ======================================================================= */
STATIC INT XhciCommand(XhciHc *H, UINT32 Type, UINT64 Param,
                       UINT32 ExtraCtrl, UINT32 *OutSlot) {
    MutexLock(&H->CmdLock);

    UINT32 Idx = XRingPush(&H->Cmd, Param, 0,
                           XHCI_TRB_TYPE(Type) | ExtraCtrl);
    UINT64 TrbPhys = H->Cmd.Phys + (UINT64)Idx * 16;

    H->CmdDone = FALSE;
    H->CmdDoneTrb = 0;
    __sync_synchronize();
    H->Db[0] = 0;   /* host controller doorbell */

    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(XHCI_CMD_TIMEOUT_MS);
    INT Rc = SUCCESS;
    for (;;) {
        XhciProcessEvents(H);
        if (H->CmdDone && H->CmdDoneTrb == TrbPhys) break;
        if (TimerTicks() - Start > Timeout) { Rc = TIMEOUT; break; }
        TimerSleep(1);
    }

    if (Rc == SUCCESS) {
        if (H->CmdDoneCode != XHCI_CC_SUCCESS) {
            COMLOG("xhci: cmd %u failed cc=%u", Type, H->CmdDoneCode);
            Rc = DEVICE_ERROR;
        }
        if (OutSlot) *OutSlot = H->CmdDoneSlot;
    } else {
        COMLOG("xhci: cmd %u timeout", Type);
    }
    MutexUnlock(&H->CmdLock);
    return Rc;
}

/* ==========================================================================
 * Context builders
 * ======================================================================= */
STATIC UINT32 *XhciSlotCtx(XhciHc *H, UINT32 *InCtx) {
    return InCtx + H->CtxSize / 4;
}
STATIC UINT32 *XhciEpCtx(XhciHc *H, UINT32 *InCtx, UINT32 Dci) {
    return InCtx + (H->CtxSize / 4) * (1 + Dci);
}

STATIC UINT8 XhciPsl(UINT8 UsbSpeed) {
    switch (UsbSpeed) {
    case USB_SPEED_LOW:        return XHCI_PS_LOW;
    case USB_SPEED_FULL:       return XHCI_PS_FULL;
    case USB_SPEED_HIGH:       return XHCI_PS_HIGH;
    case USB_SPEED_SUPER:      return XHCI_PS_SUPER;
    case USB_SPEED_SUPER_PLUS: return XHCI_PS_SUPER_PLUS;
    default:                   return XHCI_PS_FULL;
    }
}

STATIC VOID XhciBuildSlotCtx(XhciHc *H, XhciDev *Xd, UsbDevice *Dev,
                             UINT32 Entries) {
    UINT32 *S = XhciSlotCtx(H, Xd->InCtx);
    UINT32 D0 = XHCI_SLOT_D0_ROUTE(Dev->RouteString)
              | XHCI_SLOT_D0_SPEED(XhciPsl(Dev->Speed))
              | XHCI_SLOT_D0_ENTRIES(Entries);
    UINT32 D1 = XHCI_SLOT_D1_ROOTPORT(Dev->RootPort);
    UINT32 D2 = 0;

    /* Hub bit: only if the device ITSELF is a hub. At Address Device
     * time the descriptor is not read yet, so this stays 0 for now. */
    if (Dev->Descriptor.bDeviceClass == USB_CLASS_HUB)
        D0 |= XHCI_SLOT_D0_HUB;

    /* Parent Hub Slot ID / Parent Port Number: only for devices
     * behind an EXTERNAL hub (parent is not the root hub). */
    if (Dev->ParentHub && Dev->ParentHub->ParentHub) {
        XhciDev *HubXd = (XhciDev *)Dev->ParentHub->HcPriv;
        if (HubXd) {
            D2 |= XHCI_SLOT_D2_PARENTHUB(HubXd->SlotId);
            D2 |= XHCI_SLOT_D2_PARENTPORT(Dev->Port);
        }
        if (Dev->ParentHub->Descriptor.bDeviceProtocol == 2)
            D0 |= XHCI_SLOT_D0_MTT;
    }

    S[0] = D0;
    S[1] = D1;
    S[2] = D2;
    S[3] = 0;
}

STATIC VOID XhciBuildEp0Ctx(XhciHc *H, XhciDev *Xd, UINT16 Mps) {
    XhciEp *E = Xd->Eps[1];
    UINT32 *C = XhciEpCtx(H, Xd->InCtx, 1);
    UINT32 MpsField = (Xd->Speed >= XHCI_PS_SUPER) ? 512 : Mps;
    C[0] = XHCI_EP_D0_INTERVAL(0);
    C[1] = XHCI_EP_D0_CERR(3)
         | XHCI_EP_D0_TYPE(XHCI_EP_TYPE_CONTROL)
         | XHCI_EP_D0_MPS(MpsField);
    UINT64 Deq = E->Ring.Phys | XHCI_EP_D2_DCS;
    C[2] = (UINT32)(Deq & 0xFFFFFFFF);
    C[3] = (UINT32)(Deq >> 32);
    C[4] = XHCI_EP_D3_AVGTRB(8);
    C[5] = 0;
}

STATIC UINT8 XhciEpInterval(UsbDevice *Dev, UsbEndpoint *Ep) {
    UINT8 B = Ep->Desc.bInterval;
    if (Ep->Type == USB_EP_INTERRUPT) {
        if (Dev->Speed <= USB_SPEED_FULL) {
            /* LS/FS: bInterval in frames -> exponent + 3 */
            UINT8 Log = 0;
            while ((1u << (Log + 1)) <= B && Log < 7) Log++;
            UINT8 Iv = (UINT8)(3 + Log);
            return Iv > 15 ? 15 : Iv;
        }
        /* HS/SS: bInterval is exponent of 125us units */
        if (B == 0) return 0;
        return (B - 1) > 15 ? 15 : (UINT8)(B - 1);
    }
    return 0;   /* bulk / control */
}

STATIC UINT8 XhciEpType(UsbEndpoint *Ep) {
    BOOL In = (Ep->Desc.bEndpointAddress & 0x80) != 0;
    switch (Ep->Type) {
    case USB_EP_BULK:      return In ? XHCI_EP_TYPE_BULK_IN : XHCI_EP_TYPE_BULK_OUT;
    case USB_EP_INTERRUPT: return In ? XHCI_EP_TYPE_INT_IN  : XHCI_EP_TYPE_INT_OUT;
    case USB_EP_ISOCHRONOUS: return In ? XHCI_EP_TYPE_ISO_IN : XHCI_EP_TYPE_ISO_OUT;
    default:               return XHCI_EP_TYPE_CONTROL;
    }
}

/* ==========================================================================
 * Device lifecycle hooks
 * ======================================================================= */
STATIC INT XhciDeviceInit(UsbHcd *Base, UsbDevice *Dev) {
    XhciHc *H = (XhciHc *)Base;
    XhciDev *Xd = (XhciDev *)MemoryAllocate(sizeof(XhciDev));
    if (!Xd) return NO_MEMORY;
    MemSet(Xd, 0, sizeof(*Xd));
    Xd->Dev = Dev;
    Xd->Speed = XhciPsl(Dev->Speed);

    INT Rc = XhciCommand(H, XHCI_TRB_ENABLE_SLOT, 0,
                         XHCI_TRB_SLOT_TYPE(0), &Xd->SlotId);
    if (Rc != SUCCESS) { MemoryFree(Xd); return Rc; }
    if (Xd->SlotId == 0 || Xd->SlotId > H->MaxSlots) {
        MemoryFree(Xd); return DEVICE_ERROR;
    }

    Xd->OutCtx = (UINT32 *)XhciDma(H->CtxSize * 32, &Xd->OutCtxPhys);
    Xd->InCtx  = (UINT32 *)XhciDma(H->CtxSize * 33, &Xd->InCtxPhys);
    Xd->SetupBuf = XhciDma(64, &Xd->SetupPhys);
    if (!Xd->OutCtx || !Xd->InCtx || !Xd->SetupBuf) {
        Rc = NO_MEMORY; goto fail;
    }
    H->Dcbaa[Xd->SlotId] = Xd->OutCtxPhys;

    /* EP0 ring */
    XhciEp *E0 = (XhciEp *)MemoryAllocate(sizeof(XhciEp));
    if (!E0) { Rc = NO_MEMORY; goto fail; }
    MemSet(E0, 0, sizeof(*E0));
    E0->Dci = 1;
    E0->EpType = XHCI_EP_TYPE_CONTROL;
    Rc = XRingInit(&E0->Ring);
    if (Rc != SUCCESS) { MemoryFree(E0); goto fail; }
    Xd->Eps[1] = E0;
    Dev->Ep0.HcPriv = E0;

    /* Initial EP0 MPS: safe minimum for FS (8), fixed for others. */
    UINT16 Mps0;
    switch (Xd->Speed) {
    case XHCI_PS_LOW:   Mps0 = 8;  break;
    case XHCI_PS_FULL:  Mps0 = 8;  break;
    case XHCI_PS_HIGH:  Mps0 = 64; break;
    default:            Mps0 = 512; break;
    }
    E0->MaxPacket = Mps0;
    Dev->MaxPacketSize0 = (UINT8)(Mps0 > 255 ? 64 : Mps0);
    Dev->Ep0.MaxPacket = Mps0;

    MemSet(Xd->InCtx, 0, H->CtxSize * 33);
    Xd->InCtx[0] = 0;                              /* drop */
    Xd->InCtx[1] = XHCI_ICC_ADD_SLOT | XHCI_ICC_ADD_EP0;
    XhciBuildSlotCtx(H, Xd, Dev, 1);
    XhciBuildEp0Ctx(H, Xd, Mps0);

    Rc = XhciCommand(H, XHCI_TRB_ADDRESS_DEVICE, Xd->InCtxPhys,
                     XHCI_TRB_SLOT(Xd->SlotId), NULLPTR);
    if (Rc != SUCCESS) goto fail;

    H->Slots[Xd->SlotId] = Xd;
    Dev->HcPriv = Xd;
    COMLOG("xhci: slot %u enabled (port %u, speed %u)",
           Xd->SlotId, Dev->RootPort, Xd->Speed);
    return SUCCESS;

fail:
    if (Xd->SlotId)
        XhciCommand(H, XHCI_TRB_DISABLE_SLOT, 0,
                    XHCI_TRB_SLOT(Xd->SlotId), NULLPTR);
    if (Xd->Eps[1]) {
        XhciDmaFree(Xd->Eps[1]->Ring.Virt, XHCI_RING_TRBS * 16);
        MemoryFree(Xd->Eps[1]);
    }
    if (Xd->OutCtx) XhciDmaFree(Xd->OutCtx, H->CtxSize * 32);
    if (Xd->InCtx)  XhciDmaFree(Xd->InCtx, H->CtxSize * 33);
    if (Xd->SetupBuf) XhciDmaFree(Xd->SetupBuf, 64);
    MemoryFree(Xd);
    return Rc;
}

STATIC INT XhciDeviceUpdateEp0(UsbHcd *Base, UsbDevice *Dev) {
    XhciHc *H = (XhciHc *)Base;
    XhciDev *Xd = (XhciDev *)Dev->HcPriv;
    if (!Xd) return NO_OBJECT;
    /* Only FS devices can have a different real MPS0. */
    if (Xd->Speed != XHCI_PS_FULL) return SUCCESS;
    if (Dev->MaxPacketSize0 == Xd->Eps[1]->MaxPacket) return SUCCESS;

    Xd->Eps[1]->MaxPacket = Dev->MaxPacketSize0;
    MemSet(Xd->InCtx, 0, H->CtxSize * 33);
    Xd->InCtx[0] = 0;
    Xd->InCtx[1] = XHCI_ICC_ADD_SLOT | XHCI_ICC_ADD_EP0;
    XhciBuildSlotCtx(H, Xd, Dev, 1);
    XhciBuildEp0Ctx(H, Xd, Dev->MaxPacketSize0);
    return XhciCommand(H, XHCI_TRB_EVALUATE_CTX, Xd->InCtxPhys,
                       XHCI_TRB_SLOT(Xd->SlotId), NULLPTR);
}

STATIC INT XhciDeviceConfigure(UsbHcd *Base, UsbDevice *Dev) {
    XhciHc *H = (XhciHc *)Base;
    XhciDev *Xd = (XhciDev *)Dev->HcPriv;
    if (!Xd) return NO_OBJECT;

    UsbConfig *Cfg = NULLPTR;
    for (UINT32 I = 0; I < Dev->NumConfigs; I++) {
        if (Dev->Configs[I].Desc.bConfigurationValue == Dev->ActiveConfig) {
            Cfg = &Dev->Configs[I]; break;
        }
    }
    if (!Cfg) return SUCCESS;   /* no interfaces -> nothing to configure */

    MemSet(Xd->InCtx, 0, H->CtxSize * 33);
    UINT32 Add = XHCI_ICC_ADD_SLOT;
    UINT32 MaxDci = 1;

    for (UINT32 I = 0; I < Cfg->NumInterfaces; I++) {
        UsbInterface *Intf = &Cfg->Interfaces[I];
        UsbHostIface *Hi = &Intf->Altsetting[Intf->CurAltsetting];
        for (UINT32 J = 0; J < Hi->NumEndpoints; J++) {
            UsbEndpoint *Ep = &Hi->Endpoints[J];
            if (Ep->Type == USB_EP_CONTROL || Ep->Type == USB_EP_ISOCHRONOUS)
                continue;   /* iso not supported yet */
            UINT8 EpNum = Ep->Desc.bEndpointAddress & 0x0F;
            BOOL In = (Ep->Desc.bEndpointAddress & 0x80) != 0;
            UINT8 Dci = (UINT8)(2 * EpNum + (In ? 1 : 0));
            if (Dci >= 32 || Xd->Eps[Dci]) continue;

            XhciEp *E = (XhciEp *)MemoryAllocate(sizeof(XhciEp));
            if (!E) return NO_MEMORY;
            MemSet(E, 0, sizeof(*E));
            E->Dci = Dci;
            E->EpType = XhciEpType(Ep);
            E->MaxPacket = Ep->MaxPacket;
            E->Interval = XhciEpInterval(Dev, Ep);
            if (XRingInit(&E->Ring) != SUCCESS) { MemoryFree(E); return NO_MEMORY; }
            E->Active = TRUE;
            Xd->Eps[Dci] = E;
            Ep->HcPriv = E;

            UINT32 *C = XhciEpCtx(H, Xd->InCtx, Dci);
            C[0] = XHCI_EP_D0_INTERVAL(E->Interval);
            C[1] = XHCI_EP_D0_CERR(3)
                 | XHCI_EP_D0_TYPE(E->EpType)
                 | XHCI_EP_D0_MAXBURST(Ep->MaxBurst)
                 | XHCI_EP_D0_MPS(E->MaxPacket);
            UINT64 Deq = E->Ring.Phys | XHCI_EP_D2_DCS;
            C[2] = (UINT32)(Deq & 0xFFFFFFFF);
            C[3] = (UINT32)(Deq >> 32);
            C[4] = XHCI_EP_D3_AVGTRB(E->MaxPacket);
            Add |= XHCI_ICC_ADD_DCI(Dci);
            if (Dci > MaxDci) MaxDci = Dci;
        }
    }

    if (Add == XHCI_ICC_ADD_SLOT) return SUCCESS;

    Xd->InCtx[0] = 0;
    Xd->InCtx[1] = Add;
    XhciBuildSlotCtx(H, Xd, Dev, MaxDci);
    return XhciCommand(H, XHCI_TRB_CONFIGURE_EP, Xd->InCtxPhys,
                       XHCI_TRB_SLOT(Xd->SlotId), NULLPTR);
}

STATIC VOID XhciDeviceDestroy(UsbHcd *Base, UsbDevice *Dev) {
    XhciHc *H = (XhciHc *)Base;
    XhciDev *Xd = (XhciDev *)Dev->HcPriv;
    if (!Xd) return;
    XhciCommand(H, XHCI_TRB_DISABLE_SLOT, 0,
                XHCI_TRB_SLOT(Xd->SlotId), NULLPTR);
    H->Dcbaa[Xd->SlotId] = 0;
    H->Slots[Xd->SlotId] = NULLPTR;
    for (UINT32 I = 1; I < 32; I++) {
        if (Xd->Eps[I]) {
            XhciDmaFree(Xd->Eps[I]->Ring.Virt, XHCI_RING_TRBS * 16);
            MemoryFree(Xd->Eps[I]);
        }
    }
    if (Xd->OutCtx) XhciDmaFree(Xd->OutCtx, H->CtxSize * 32);
    if (Xd->InCtx)  XhciDmaFree(Xd->InCtx, H->CtxSize * 33);
    if (Xd->SetupBuf) XhciDmaFree(Xd->SetupBuf, 64);
    MemoryFree(Xd);
    Dev->HcPriv = NULLPTR;
}

/* ==========================================================================
 * URB enqueue
 * ======================================================================= */
STATIC VOID XhciFreeUrbInfo(XhciUrbInfo *Info) {
    if (!Info) return;
    if (Info->DmaVirt)
        XhciDmaFree(Info->DmaVirt, (USIZE)Info->DmaPages * PAGE_SIZE);
    MemoryFree(Info);
}

STATIC INT XhciUrbEnqueue(UsbHcd *Base, Urb *U) {
    XhciHc *H = (XhciHc *)Base;
    UsbDevice *Dev = U->Dev;
    XhciDev *Xd = (XhciDev *)Dev->HcPriv;
    if (!Xd) return NO_OBJECT;

    BOOL IsControl = (U->SetupPacket != NULLPTR);
    BOOL IsIn      = UsbPipeDirIn(U->Pipe);
    UINT8 Dci;
    if (IsControl) {
        Dci = 1;
    } else {
        UINT8 EpNum = UsbPipeEndpoint(U->Pipe);
        Dci = (UINT8)(2 * EpNum + (IsIn ? 1 : 0));
    }
    XhciEp *E = Xd->Eps[Dci];
    if (!E || (!E->Active && Dci != 1)) return NO_OBJECT;

    UINTPTR F = SpinLockAcquireIrq(&E->Ring.Lock);
    if (E->InFlight) {
        SpinLockReleaseIrq(&E->Ring.Lock, F);
        return BUSY;
    }

    XhciUrbInfo *Info = (XhciUrbInfo *)MemoryAllocate(sizeof(XhciUrbInfo));
    if (!Info) { SpinLockReleaseIrq(&E->Ring.Lock, F); return NO_MEMORY; }
    MemSet(Info, 0, sizeof(*Info));
    Info->Ep = E;
    Info->IsIn = IsIn;
    Info->DataLen = U->TransferLen;

    /* Bounce buffer (caller memory may be non-contiguous heap). */
    if (U->TransferLen > 0 && U->TransferBuffer) {
        Info->DmaPages = (U->TransferLen + PAGE_SIZE - 1) / PAGE_SIZE;
        Info->DmaVirt = XhciDma((USIZE)Info->DmaPages * PAGE_SIZE,
                               &Info->DmaPhys);
        if (!Info->DmaVirt) {
            MemoryFree(Info);
            SpinLockReleaseIrq(&E->Ring.Lock, F);
            return NO_MEMORY;
        }
        if (!IsIn) MemCpy(Info->DmaVirt, U->TransferBuffer, U->TransferLen);
    }

    Info->IsControl = IsControl;

    if (IsControl) {
        if (!U->SetupPacket) {
            XhciFreeUrbInfo(Info);
            SpinLockReleaseIrq(&E->Ring.Lock, F);
            return INCORRECT_VALUE;
        }
        MemCpy(Xd->SetupBuf, U->SetupPacket, 8);
        UINT32 Trt = (U->TransferLen == 0) ? XHCI_TRB_TRT_NO
                   : IsIn ? XHCI_TRB_TRT_IN : XHCI_TRB_TRT_OUT;
		UINT64 SetupData = 0;
		MemCpy(&SetupData, U->SetupPacket, 8);

		UINT32 SetupIdx = XRingPush(&E->Ring, SetupData, 8,
          		XHCI_TRB_TYPE(XHCI_TRB_SETUP_STAGE) | XHCI_TRB_IDT | Trt);
        Info->SetupTrbPhys = E->Ring.Phys + (UINT64)SetupIdx * 16;

        if (U->TransferLen > 0) {
            UINT32 DataIdx = XRingPush(&E->Ring, Info->DmaPhys, U->TransferLen,
                  XHCI_TRB_TYPE(XHCI_TRB_DATA_STAGE)
                | (IsIn ? XHCI_TRB_DIR : 0)
                | XHCI_TRB_ISP);
            Info->DataTrbPhys = E->Ring.Phys + (UINT64)DataIdx * 16;
        }
        UINT32 SIdx = XRingPush(&E->Ring, 0, 0,
                  XHCI_TRB_TYPE(XHCI_TRB_STATUS_STAGE)
                | (IsIn ? 0 : XHCI_TRB_DIR)
                | XHCI_TRB_IOC);
        Info->StatusTrbPhys = E->Ring.Phys + (UINT64)SIdx * 16;
    } else {
        UINT32 Idx = XRingPush(&E->Ring, Info->DmaPhys, U->TransferLen,
                  XHCI_TRB_TYPE(XHCI_TRB_NORMAL) | XHCI_TRB_IOC | XHCI_TRB_ISP);
        Info->DataTrbPhys   = E->Ring.Phys + (UINT64)Idx * 16;
        Info->StatusTrbPhys = Info->DataTrbPhys;
        Info->SetupTrbPhys  = Info->DataTrbPhys;
    }

    E->InFlight = U;
    U->HcPriv = Info;
    U->Status = USB_STATUS_INPROGRESS;
    U->State = URB_STATE_ACTIVE;
    __sync_synchronize();
    H->Db[Xd->SlotId] = Dci;
    SpinLockReleaseIrq(&E->Ring.Lock, F);
    return SUCCESS;
}

STATIC INT XhciUrbDequeue(UsbHcd *Base, Urb *U) {
    XhciHc *H = (XhciHc *)Base;
    XhciDev *Xd = (XhciDev *)U->Dev->HcPriv;
    if (!Xd) return SUCCESS;
    UINT8 Dci = (U->SetupPacket != NULLPTR)
              ? 1
              : (UINT8)(2 * UsbPipeEndpoint(U->Pipe) +
                        (UsbPipeDirIn(U->Pipe) ? 1 : 0));
    XhciEp *E = Xd->Eps[Dci];
    if (!E) return SUCCESS;

    UINTPTR F = SpinLockAcquireIrq(&E->Ring.Lock);
    if (E->InFlight != U) {
        SpinLockReleaseIrq(&E->Ring.Lock, F);
        return SUCCESS;
    }
    E->InFlight = NULLPTR;
    XhciUrbInfo *Info = (XhciUrbInfo *)U->HcPriv;
    U->HcPriv = NULLPTR;
    SpinLockReleaseIrq(&E->Ring.Lock, F);

    XhciCommand(H, XHCI_TRB_STOP_EP, 0,
                XHCI_TRB_SLOT(Xd->SlotId) | XHCI_TRB_EP(Dci), NULLPTR);

    F = SpinLockAcquireIrq(&E->Ring.Lock);
    XRingReset(&E->Ring);
    SpinLockReleaseIrq(&E->Ring.Lock, F);

    XhciCommand(H, XHCI_TRB_SET_TR_DEQ, E->Ring.Phys | XHCI_EP_D2_DCS,
                XHCI_TRB_SLOT(Xd->SlotId) | XHCI_TRB_EP(Dci), NULLPTR);

    XhciFreeUrbInfo(Info);
    U->Status = USB_STATUS_CANCELED;
    U->Active = FALSE;
    return SUCCESS;
}


/* ==========================================================================
 * Root hub control (PORTSC <-> hub class requests)
 * ======================================================================= */
STATIC INT XhciHubControl(UsbHcd *Base, UINT16 Type, UINT16 Feature,
                          UINT16 Port, UINT8 *Buf, UINT16 Len) {
    XhciHc *H = (XhciHc *)Base;
    if (Port == 0 || Port > H->MaxPorts) return INCORRECT_VALUE;
    UINT32 Off = XHCI_PORTSC(Port);

    switch (Type) {
    case HCD_GET_PORT_STATUS: {
        if (Len < 4 || !Buf) return INCORRECT_VALUE;
        UINT32 Ps = Xrd(H->Op, Off);
        UINT16 St = 0, Ch = 0;
        if (Ps & XHCI_PORT_CCS) St |= USB_PORT_STAT_CONNECTION;
        if (Ps & XHCI_PORT_PED) St |= USB_PORT_STAT_ENABLE;
        if (Ps & XHCI_PORT_OCA) St |= USB_PORT_STAT_OVERCURRENT;
        if (Ps & XHCI_PORT_PR)  St |= USB_PORT_STAT_RESET;
        if (Ps & XHCI_PORT_PP)  St |= USB_PORT_STAT_POWER;
        UINT32 Speed = (Ps & XHCI_PORT_SPEED_MASK) >> XHCI_PORT_SPEED_SHIFT;
        if (Speed == XHCI_PS_LOW)  St |= USB_PORT_STAT_LOW_SPEED;
        if (Speed == XHCI_PS_HIGH) St |= USB_PORT_STAT_HIGH_SPEED;
        if (Speed >= XHCI_PS_SUPER) St |= USB_PORT_STAT_SUPER_SPEED;
        if (Ps & XHCI_PORT_CSC) Ch |= USB_PORT_STAT_C_CONNECTION;
        if (Ps & XHCI_PORT_PEC) Ch |= USB_PORT_STAT_C_ENABLE;
        if (Ps & XHCI_PORT_PRC) Ch |= USB_PORT_STAT_C_RESET;
        if (Ps & XHCI_PORT_OCC) Ch |= USB_PORT_STAT_C_OVERCURRENT;
        *(UINT32 *)Buf = (UINT32)St | ((UINT32)Ch << 16);
        return SUCCESS;
    }
    case HCD_SET_PORT_FEATURE: {
        UINT32 V = XhciPortNeutral(Xrd(H->Op, Off));
        if (Feature == USB_PORT_FEAT_RESET) {
            Xwr(H->Op, Off, V | XHCI_PORT_PR);
            UINT64 Start = TimerTicks();
            UINT64 Timeout = TimerMsToTicks(XHCI_PORT_RESET_MS);
            while (Xrd(H->Op, Off) & XHCI_PORT_PR) {
                if (TimerTicks() - Start > Timeout) return TIMEOUT;
                TimerMdelay(5);
            }
            /* Clear change bits after reset. */
            V = XhciPortNeutral(Xrd(H->Op, Off));
            Xwr(H->Op, Off, V | XHCI_PORT_CSC | XHCI_PORT_PRC | XHCI_PORT_PLC);
            return (Xrd(H->Op, Off) & XHCI_PORT_PED) ? SUCCESS : DEVICE_ERROR;
        }
        if (Feature == USB_PORT_FEAT_POWER) {
            Xwr(H->Op, Off, V | XHCI_PORT_PP);
            TimerMdelay(20);
            V = XhciPortNeutral(Xrd(H->Op, Off));
            Xwr(H->Op, Off, V | XHCI_PORT_PLC);
            return SUCCESS;
        }
        return NOT_SUPPORTED;
    }
    case HCD_CLEAR_PORT_FEATURE: {
        UINT32 V = XhciPortNeutral(Xrd(H->Op, Off));
        UINT32 Clear = 0;
        switch (Feature) {
        case USB_PORT_FEAT_C_CONNECTION:  Clear = XHCI_PORT_CSC; break;
        case USB_PORT_FEAT_C_ENABLE:      Clear = XHCI_PORT_PEC; break;
        case USB_PORT_FEAT_C_RESET:       Clear = XHCI_PORT_PRC; break;
        case USB_PORT_FEAT_C_OVER_CURRENT: Clear = XHCI_PORT_OCC; break;
        default: return NOT_SUPPORTED;
        }
        Xwr(H->Op, Off, V | Clear);
        return SUCCESS;
    }
    case HCD_RESET_PORT:
        return XhciHubControl(Base, HCD_SET_PORT_FEATURE,
                              USB_PORT_FEAT_RESET, Port, NULLPTR, 0);
    }
    return INCORRECT_VALUE;
}

/* ==========================================================================
 * HCD ops
 * ======================================================================= */
STATIC CONST UsbHcdOps GXhciOps = {
    .DeviceInit      = XhciDeviceInit,
    .DeviceUpdateEp0 = XhciDeviceUpdateEp0,
    .DeviceConfigure = XhciDeviceConfigure,
    .DeviceDestroy   = XhciDeviceDestroy,
    .UrbEnqueue      = XhciUrbEnqueue,
    .UrbDequeue      = XhciUrbDequeue,
    .HubControl      = XhciHubControl,
    .Poll            = XhciPoll,
    .IrqHandler      = NULLPTR,   /* IRQ goes through the asm stub */
};

/* ==========================================================================
 * BIOS ownership handoff (USBLEG_SUPP extended capability)
 * ======================================================================= */
STATIC VOID XhciBiosHandoff(XhciHc *H, UINT32 Xecp) {
    UINT32 Off = Xecp;
    for (INT I = 0; I < 32 && Off; I++) {
        UINT32 Cap = Xrd(H->Cap, Off);
        UINT32 Id = Cap & 0xFF;
        if (Id == XHCI_EXT_CAP_LEGACY) {
            if (Cap & (1u << 16)) {   /* BIOS owned */
                Xwr(H->Cap, Off, Cap | (1u << 24));  /* request OS ownership */
                UINT64 Start = TimerTicks();
                UINT64 Timeout = TimerMsToTicks(1000);
                while (Xrd(H->Cap, Off) & (1u << 16)) {
                    if (TimerTicks() - Start > Timeout) {
                        StdWarnPrintf("xhci: BIOS handoff timeout\n");
                        break;
                    }
                    TimerMdelay(10);
                }
            }
            return;
        }
        UINT32 Next = (Cap >> 8) & 0xFF;
        if (Next == 0) break;
        Off += Next * 4;
    }
}

/* ==========================================================================
 * Controller bring-up
 * ======================================================================= */
STATIC INT XhciBringUp(XhciHc *H) {
    /* Halt if running. */
    UINT32 Cmd = Xrd(H->Op, XHCI_OP_USBCMD);
    if (Cmd & XHCI_CMD_RS) {
        Xwr(H->Op, XHCI_OP_USBCMD, Cmd & ~XHCI_CMD_RS);
        UINT64 Start = TimerTicks();
        while (!(Xrd(H->Op, XHCI_OP_USBSTS) & XHCI_STS_HCH)) {
            if (TimerTicks() - Start > TimerMsToTicks(1000)) return TIMEOUT;
            TimerMdelay(1);
        }
    }
    /* Reset. */
    Xwr(H->Op, XHCI_OP_USBCMD, XHCI_CMD_HCRST);
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(1000);
    while ((Xrd(H->Op, XHCI_OP_USBCMD) & XHCI_CMD_HCRST) ||
           (Xrd(H->Op, XHCI_OP_USBSTS) & XHCI_STS_CNR)) {
        if (TimerTicks() - Start > Timeout) {
            COMLOG("xhci: HCRST timeout");
            return TIMEOUT;
        }
        TimerMdelay(1);
    }
    COMLOG("xhci: reset complete");

    /* Scratchpad buffers. */
    if (H->MaxScratch > 0) {
        if (H->MaxScratch > 256) return NOT_SUPPORTED;
        H->ScratchArr = (UINT64 *)XhciDma(H->MaxScratch * 8,
                                          &H->ScratchArrPhys);
        if (!H->ScratchArr) return NO_MEMORY;
        for (UINT32 I = 0; I < H->MaxScratch; I++) {
            UINT64 P;
            VOID *V = XhciDma(PAGE_SIZE, &P);
            if (!V) return NO_MEMORY;
            H->ScratchPages[H->ScratchPagesCount++] = V;
            H->ScratchArr[I] = P;
        }
    }

    /* DCBAA. */
    H->Dcbaa = (UINT64 *)XhciDma((H->MaxSlots + 1) * 8, &H->DcbaaPhys);
    if (!H->Dcbaa) return NO_MEMORY;
    if (H->MaxScratch > 0) H->Dcbaa[0] = H->ScratchArrPhys;
    Xwr64(H->Op, XHCI_OP_DCBAAP, H->DcbaaPhys);

    /* MaxSlotsEn. */
    Xwr(H->Op, XHCI_OP_CONFIG, H->MaxSlots);

    /* Command ring. */
    if (XRingInit(&H->Cmd) != SUCCESS) return NO_MEMORY;
    Xwr64(H->Op, XHCI_OP_CRCR, H->Cmd.Phys | XHCI_CRCR_RCS);

    /* Event ring + ERST (single segment). */
    H->EvtVirt = (UINT32 *)XhciDma(XHCI_EVT_TRBS * 16, &H->EvtPhys);
    if (!H->EvtVirt) return NO_MEMORY;
    H->EvtDeq = 0;
    H->EvtCycle = 1;
    H->Erst = (XhciErstEntry *)XhciDma(sizeof(XhciErstEntry), &H->ErstPhys);
    if (!H->Erst) return NO_MEMORY;
    H->Erst[0].RingSegmentBase = H->EvtPhys;
    H->Erst[0].RingSegmentSize = XHCI_EVT_TRBS;

    VOLATILE UINT8 *Ir0 = H->Rt + XHCI_RT_IR_BASE;
    Xwr(Ir0, XHCI_IR_IMAN, XHCI_IMAN_IP);      /* clear pending */
    Xwr(Ir0, XHCI_IR_IMOD, 0);
    Xwr(Ir0, XHCI_IR_ERSTSZ, 1);
    Xwr64(Ir0, XHCI_IR_ERDP, H->EvtPhys | XHCI_ERDP_EHB);
    Xwr64(Ir0, XHCI_IR_ERSTBA, H->ErstPhys);
    Xwr(Ir0, XHCI_IR_IMAN, XHCI_IMAN_IE);

    /* Run. */
    Xwr(H->Op, XHCI_OP_USBCMD,
        Xrd(H->Op, XHCI_OP_USBCMD) | XHCI_CMD_INTE | XHCI_CMD_RS);
    Start = TimerTicks();
    while (Xrd(H->Op, XHCI_OP_USBSTS) & XHCI_STS_HCH) {
        if (TimerTicks() - Start > TimerMsToTicks(1000)) return TIMEOUT;
        TimerMdelay(1);
    }
    COMLOG("xhci: controller running");

    /* Power on ports. */
    if (H->Ppc) {
        for (UINT32 P = 1; P <= H->MaxPorts; P++) {
            UINT32 Off = XHCI_PORTSC(P);
            UINT32 V = Xrd(H->Op, Off);
            if (!(V & XHCI_PORT_PP)) {
                Xwr(H->Op, Off, XhciPortNeutral(V) | XHCI_PORT_PP);
                TimerMdelay(20);
                V = Xrd(H->Op, Off);
                Xwr(H->Op, Off, XhciPortNeutral(V) | XHCI_PORT_PLC);
            }
        }
    }
    
	/* Initial port scan — catch devices already connected at boot. */
	for (UINT32 P = 1; P <= H->MaxPorts; P++) {
    	UINT32 Off = XHCI_PORTSC(P);
    	UINT32 Ps = Xrd(H->Op, Off);
    	if (Ps & XHCI_PORT_CCS) {
        	COMLOG("xhci: port %u: device already connected (ps=0x%08X)", P, Ps);
        	H->RootChange = TRUE;   /* force HubPoll to rescan */
    	}
	}
    return SUCCESS;
}

/* ==========================================================================
 * PCI attach
 * ======================================================================= */
EXTERN(VOID, XhciIrqStub(VOID));

STATIC INT XhciAttach(PciDevice *Pci) {
    if (GXhciCount >= XHCI_MAX_HC) return NO_MEMORY;
    XhciHc *H = &GXhci[GXhciCount];
    MemSet(H, 0, sizeof(*H));
    H->Pci = Pci;
    H->Base.Ops = &GXhciOps;
    H->Base.Priv = H;
    H->Base.Speed = USB_SPEED_SUPER;
    MutexInit(&H->CmdLock, "xhci-cmd");
    SpinLockInit(&H->EvtLock);

    PciEnable(Pci);
    PciEnableBusmaster(Pci);
    PciEnableMemorySpace(Pci);

    UINT64 Bar = Pci->Bars[0] & ~0xFULL;
    if (!Bar) return DEVICE_INVALID;
    H->Base.MmioPhys = Bar;
    H->Cap = (VOLATILE UINT8 *)PhysToVirt(Bar);
    H->Base.MmioBase = (VOID *)H->Cap;

    UINT32 Hcs1 = Xrd(H->Cap, XHCI_HCSPARAMS1);
    UINT32 Hcs2 = Xrd(H->Cap, XHCI_HCSPARAMS2);
    UINT32 Hcc1 = Xrd(H->Cap, XHCI_HCCPARAMS1);
    UINT8 CapLen = *(VOLATILE UINT8 *)(H->Cap + XHCI_CAPLENGTH);
    H->MaxSlots = XHCI_HCS1_MAXSLOTS(Hcs1);
    H->MaxPorts = XHCI_HCS1_MAXPORTS(Hcs1);
    H->MaxIntrs = XHCI_HCS1_MAXINTRS(Hcs1);
    H->MaxScratch = (XHCI_HCS2_SCRATCH_HI(Hcs2) << 5) |
                     XHCI_HCS2_SCRATCH_LO(Hcs2);
    H->CtxSize = (Hcc1 & XHCI_HCC1_CSZ) ? 64 : 32;
    H->Ac64 = (Hcc1 & XHCI_HCC1_AC64) != 0;
    H->Ppc = (Hcc1 & XHCI_HCC1_PPC) != 0;
    H->Op = H->Cap + CapLen;
    H->Db = (VOLATILE UINT32 *)(H->Cap + (Xrd(H->Cap, XHCI_DBOFF) & ~0x3u));
    H->Rt = H->Cap + (Xrd(H->Cap, XHCI_RTSOFF) & ~0x1Fu);

    SnPrintf(H->Base.Name, sizeof(H->Base.Name), "xhci%u", GXhciCount);
    H->Base.NumPorts = (UINT8)(H->MaxPorts > USB_MAXCHILDREN
                               ? USB_MAXCHILDREN : H->MaxPorts);
    H->Base.Vector = (UINT8)(XHCI_VECTOR_BASE + GXhciCount);
    ListInit(&H->Base.Devices);
    ListInit(&H->Base.Drivers);
    SpinLockInit(&H->Base.Lock);

    COMLOG("xhci: slots=%u ports=%u ctx=%u scratch=%u ac64=%u",
           H->MaxSlots, H->MaxPorts, H->CtxSize, H->MaxScratch, H->Ac64);

    XhciBiosHandoff(H, XHCI_HCC1_XECP(Hcc1));

    INT Rc = XhciBringUp(H);
    if (Rc != SUCCESS) {
        StdErrPrintf("xhci: bring-up failed (%d)\n", Rc);
        return Rc;
    }

    /* Interrupts: try MSI first, fall back to INTx. */
    HalIrqInstallHandler(H->Base.Vector, (VOID (*)())XhciIrqStub, 0);
    if (PciEnableMsi(Pci, H->Base.Vector, HalIrqGetLocalApicId()) == SUCCESS) {
        H->Msi = TRUE;
    } else {
        H->Base.Irq = Pci->InterruptLine;
        UINT32 Flags = HAL_IRQ_FLAG_LEVEL_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_LOW;
        if (HalIrqResolve(H->Base.Irq, &H->Base.Gsi, &Flags) != SUCCESS) {
            H->Base.Gsi = H->Base.Irq;
            Flags = HAL_IRQ_FLAG_EDGE_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_HIGH;
        }
        HalIrqRoute(H->Base.Gsi, H->Base.Vector,
                    HalIrqGetLocalApicId(), Flags);
        HalIrqUnmask(H->Base.Gsi);
    }

    H->Driver = KDriverGenerateStruct("xHCI", DCL1, TRUE, H, NULLPTR);
    if (H->Driver) KDriverRegister(H->Driver);

    SysDevice *PciBus = PciGetSysDevice();
    if (!PciBus) PciBus = SysDeviceGetRoot();
    H->SysDev = SysDeviceCreate(PciBus, H->Base.Name,
                                "xHCI USB 3.x Host Controller",
                                SYSDEV_TYPE_CONTROLLER);
    if (H->SysDev) {
        SysDeviceAddResource(H->SysDev, SYSDEV_RES_MMIO, Bar,
                             Pci->BarSizes[0] ? Pci->BarSizes[0] : 0x4000);
        SysDeviceSetPropU32(H->SysDev, "ports", H->MaxPorts);
        SysDeviceSetPropU32(H->SysDev, "slots", H->MaxSlots);
        SysDeviceSetPropU32(H->SysDev, "vector", H->Base.Vector);
        SysDeviceSetProp(H->SysDev, "msi", H->Msi ? "yes" : "no");
        SysDeviceSetState(H->SysDev, SYSDEV_STATE_ENABLED);
        if (H->Driver) SysDeviceBindDriver(H->SysDev, H->Driver);
    }

    H->Base.Initialized = TRUE;
    UsbRegisterHcd(&H->Base);
    GXhciCount++;
    StdOutPrintf("xhci: %s attached (%u ports, %s)\n",
                 H->Base.Name, H->MaxPorts, H->Msi ? "MSI" : "INTx");
    return SUCCESS;
}

INT XhciInit(VOID) {
    INT Found = 0;
    for (PciDevice *D = PciGetFirst(); D; D = PciGetNext(D)) {
        if (D->ClassCode == 0x0C && D->SubClass == 0x03 &&
            D->ProgIf == 0x30) {
            if (XhciAttach(D) == SUCCESS) Found++;
        }
    }
    return Found ? SUCCESS : NOT_FOUND;
}
