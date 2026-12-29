#include <Drivers/Usb/Uhci.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Allocator.h>
#include <Drivers/Pci.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Mem/Paging.h>
#include <Usb/UsbHub.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Io/StdWarn.h>
#include <Lib/StdIo.h>
#include <Asm/Io.h>
#include <Usb/Usb.h>
#include <Hal/Irq.h>
#include <KDriver.h>
#include <Return.h>

#define UHCI_MAX_HC         4
#define UHCI_FRAME_MS       1
#define UHCI_TIMEOUT_MS     1000
#define UHCI_VECTOR_BASE    0x77

STATIC UhciHcd GUhci[UHCI_MAX_HC];
STATIC UINT32 GUhciCount = 0;

/* ==========================================================================
 * I/O helpers
 * ======================================================================= */
STATIC INLINE VOID UhciOutw(UhciHcd *H, UINT16 Reg, UINT16 Val) {
    Outw(H->IoBase + Reg, Val);
}

STATIC INLINE UINT16 UhciInw(UhciHcd *H, UINT16 Reg) {
    return Inw(H->IoBase + Reg);
}

STATIC INLINE VOID UhciOutl(UhciHcd *H, UINT16 Reg, UINT32 Val) {
    Outl(H->IoBase + Reg, Val);
}

STATIC INLINE UINT32 UhciInl(UhciHcd *H, UINT16 Reg) {
    return Inl(H->IoBase + Reg);
}

/* ==========================================================================
 * Physical memory helpers
 * ======================================================================= */
STATIC VOID *UhciAllocPhys(UINT32 Bytes, UINT32 Align, UINT64 *PhysOut) {
    UINT32 Pages = (Bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if (Pages == 0) Pages = 1;
    UINT64 Phys = PhysAllocAllocateAlignedBelow(PhysAllocGet(), Pages, Align,
                                                 0x100000000ULL, NULLPTR);
    if (!Phys) return NULLPTR;
    VOID *Virt = (VOID*)PhysToVirt(Phys);
    MemSet(Virt, 0, Pages * PAGE_SIZE);
    if (PhysOut) *PhysOut = Phys;
    return Virt;
}

STATIC VOID UhciFreePhys(VOID *Virt, UINT32 Bytes) {
    if (!Virt) return;
    UINT32 Pages = (Bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if (Pages == 0) Pages = 1;
    PhysAllocFreeRange(PhysAllocGet(), (VOID*)VirtToPhys((UINT64)Virt), Pages);
}

STATIC UINT64 UhciPhys(VOID *Ptr) {
    return VirtToPhys((UINT64)Ptr);
}

/* ==========================================================================
 * QH/TD pool management
 * ======================================================================= */
STATIC UhciQh *UhciAllocQh(UhciHcd *H) {
    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    for (UINT32 I = 0; I < UHCI_MAX_QH; I++) {
        UINT32 Idx = (H->QhUsed + I) % UHCI_MAX_QH;
        if (!H->QhPool[Idx].InUse) {
            H->QhUsed = (Idx + 1) % UHCI_MAX_QH;
            UhciQh *Qh = &H->QhPool[Idx];
            MemSet(Qh, 0, sizeof(*Qh));
            Qh->InUse = TRUE;
            Qh->Link = UHCI_PTR_TERM;
            Qh->Element = UHCI_PTR_TERM;
            SpinLockReleaseIrq(&H->Lock, F);
            return Qh;
        }
    }
    SpinLockReleaseIrq(&H->Lock, F);
    return NULLPTR;
}


STATIC UhciTd *UhciAllocTd(UhciHcd *H) {
    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    for (UINT32 I = 0; I < UHCI_MAX_TD; I++) {
        UINT32 Idx = (H->TdUsed + I) % UHCI_MAX_TD;
        if (!H->TdPool[Idx].InUse) {
            H->TdUsed = (Idx + 1) % UHCI_MAX_TD;
            UhciTd *Td = &H->TdPool[Idx];
            MemSet(Td, 0, sizeof(*Td));
            Td->InUse = TRUE;
            Td->Link = UHCI_PTR_TERM;
            SpinLockReleaseIrq(&H->Lock, F);
            return Td;
        }
    }
    SpinLockReleaseIrq(&H->Lock, F);
    return NULLPTR;
}

/* ==========================================================================
 * TD construction helpers
 * ======================================================================= */
STATIC VOID UhciTdSetupToken(UhciTd *Td, UINT8 Pid, UINT8 DevAddr,
                             UINT8 Endpt, UINT8 Toggle, UINT16 MaxPkt) {
    Td->Token = ((UINT32)Pid << UHCI_TOKEN_PID_SHIFT) |
                ((UINT32)DevAddr << UHCI_TOKEN_DEVADDR_SHIFT) |
                ((UINT32)Endpt << UHCI_TOKEN_ENDPT_SHIFT) |
                ((UINT32)Toggle << UHCI_TOKEN_TOGGLE_SHIFT) |
                ((UINT32)MaxPkt << UHCI_TOKEN_MAXPKT_SHIFT);
}

STATIC VOID UhciTdSetupControl(UhciTd *Td, UINT8 Pid, UINT8 DevAddr,
                               UINT8 Endpt, UINT8 Toggle, UINT16 MaxPkt,
                               UINT8 Speed, VOID *Buffer, UINT32 BufLen) {
    (VOID)MaxPkt;
    UINT32 EncodedLen = (BufLen == 0) ? 0x7FFU : ((BufLen - 1U) & 0x7FFU);
    UhciTdSetupToken(Td, Pid, DevAddr, Endpt, Toggle, (UINT16)EncodedLen);
    if (Buffer && BufLen > 0) {
        Td->Buffer = (UINT32)UhciPhys(Buffer);
        Td->VirtBuf = Buffer;
        Td->BufLen = BufLen;
    } else {
        Td->Buffer = 0;
        Td->VirtBuf = NULLPTR;
        Td->BufLen = 0;
    }
    Td->Status = UHCI_TD_ACTIVE | (3U << 27);
    if (Speed == USB_SPEED_LOW) {
        Td->Status |= UHCI_TD_LS;
    }
}

/* ==========================================================================
 * Controller reset and operational state
 * ======================================================================= */
STATIC INT UhciHcReset(UhciHcd *H) {
    COMLOG("uhci: asserting HCRESET at io=0x%X", H->IoBase);
    UhciOutw(H, UHCI_USBCMD, UHCI_CMD_HCRESET);
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(100);
    while (UhciInw(H, UHCI_USBCMD) & UHCI_CMD_HCRESET) {
        if (TimerTicks() - Start > Timeout) {
            COMLOG("uhci: HCRESET timeout!");
            return TIMEOUT;
        }
        CpuPause();
    }
    COMLOG("uhci: HCRESET complete");
    return SUCCESS;
}

STATIC VOID UhciStopController(UhciHcd *H) {
    UhciOutw(H, UHCI_USBCMD, 0);
    TimerMdelay(10);
    UhciOutw(H, UHCI_USBSTS, 0xFFFF);
    UhciOutw(H, UHCI_USBINTR, 0);
}

STATIC INT UhciStartController(UhciHcd *H) {
    COMLOG("uhci: starting controller, frbase=0x%llX", H->FrameListPhys);

    UhciOutl(H, UHCI_FRBASEADD, (UINT32)H->FrameListPhys);
    UhciOutw(H, UHCI_FRNUM, 0);
    UhciOutw(H, UHCI_SOFMOD, 0x0040);
    UhciOutw(H, UHCI_USBSTS, 0xFFFF);
    UhciOutw(H, UHCI_USBINTR, UHCI_INTR_IOC | UHCI_INTR_TIE);

    COMLOG("uhci: writing USBCMD RS|MAXP|CF = 0x%X",
           UHCI_CMD_RS | UHCI_CMD_MAXP | UHCI_CMD_CF);
    UhciOutw(H, UHCI_USBCMD, UHCI_CMD_RS | UHCI_CMD_MAXP | UHCI_CMD_CF);

    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(100);
    /* After RS=1, HCHALTED should clear. Wait for it. */
    while ((UhciInw(H, UHCI_USBSTS) & UHCI_STS_HCHALTED)) {
        if (TimerTicks() - Start > Timeout) {
            COMLOG("uhci: start timeout, USBSTS=0x%X", UhciInw(H, UHCI_USBSTS));
            return TIMEOUT;
        }
        CpuPause();
    }

    COMLOG("uhci: controller running, USBSTS=0x%X, FRNUM=%u",
           UhciInw(H, UHCI_USBSTS), UhciInw(H, UHCI_FRNUM));
    return SUCCESS;
}

/* ==========================================================================
 * Frame list initialization
 * ======================================================================= */
STATIC VOID UhciInitFrameList(UhciHcd *H) {
    for (INT I = 0; I < UHCI_FRAMELIST_SIZE; I++) {
        H->FrameListVirt[I] = UHCI_PTR_TERM;
    }
    COMLOG("uhci: frame list initialized (%u entries at phys 0x%llX)",
           UHCI_FRAMELIST_SIZE, H->FrameListPhys);
}

/* ==========================================================================
 * Async schedule — link QH into chain after dummy head
 *
 * FIX: properly insert QH into the async chain. The dummy head's Link
 * field points to the first real QH (or TERM). New QHs are inserted
 * right after the head, pushing existing QHs further down.
 * ======================================================================= */
STATIC VOID UhciLinkQh(UhciHcd *H, UhciQh *Qh) {
    /* Software chain */
    Qh->NextQh = H->AsyncHead->NextQh;
    H->AsyncHead->NextQh = Qh;

    /* Hardware chain: Qh->Link takes over what AsyncHead->Link pointed to */
    Qh->Link = H->AsyncHead->Link;

    /* AsyncHead->Link now points to Qh */
    H->AsyncHead->Link = (UINT32)UhciPhys(Qh) | UHCI_PTR_QH;
}

STATIC VOID UhciInitAsyncSchedule(UhciHcd *H) {
    H->AsyncHead = UhciAllocQh(H);
    if (!H->AsyncHead) return;
    H->AsyncHead->Link = UHCI_PTR_TERM;
    H->AsyncHead->Element = UHCI_PTR_TERM;

    for (INT I = 0; I < UHCI_FRAMELIST_SIZE; I++) {
        H->FrameListVirt[I] = (UINT32)UhciPhys(H->AsyncHead) | UHCI_PTR_QH;
    }
}


/* ==========================================================================
 * Port control
 * ======================================================================= */
STATIC INT UhciPortReset(UhciHcd *H, UINT8 Port) {
    if (Port == 0 || Port > 2) return INCORRECT_VALUE;
    UINT16 Reg = (Port == 1) ? UHCI_PORTSC1 : UHCI_PORTSC2;

    COMLOG("uhci: resetting port %u, PORTSC before=0x%04X",
           Port, UhciInw(H, Reg));

    UhciOutw(H, Reg, UHCI_PORTSC_RESET);
    TimerMdelay(50);
    UhciOutw(H, Reg, 0);
    TimerMdelay(10);

    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(100);
    while (UhciInw(H, Reg) & UHCI_PORTSC_RESET) {
        if (TimerTicks() - Start > Timeout) {
            COMLOG("uhci: port %u reset timeout", Port);
            return TIMEOUT;
        }
        TimerMdelay(1);
    }

    UINT16 Status = UhciInw(H, Reg);
    COMLOG("uhci: port %u after reset: PORTSC=0x%04X", Port, Status);

    /* Enable the port */
    UhciOutw(H, Reg, Status | UHCI_PORTSC_PE);
    TimerMdelay(10);
    Status = UhciInw(H, Reg);

    COMLOG("uhci: port %u after enable: PORTSC=0x%04X (CCS=%u PE=%u LSDA=%u)",
           Port, Status,
           (Status & UHCI_PORTSC_CCS) ? 1 : 0,
           (Status & UHCI_PORTSC_PE) ? 1 : 0,
           (Status & UHCI_PORTSC_LSDA) ? 1 : 0);

    if (!(Status & UHCI_PORTSC_CCS)) {
        COMLOG("uhci: port %u: no device connected", Port);
        return NO_OBJECT;
    }
    if (!(Status & UHCI_PORTSC_PE)) {
        COMLOG("uhci: port %u: port not enabled", Port);
        return DEVICE_ERROR;
    }
    return SUCCESS;
}

STATIC UINT8 UhciPortSpeed(UhciHcd *H, UINT8 Port) {
    UINT16 Reg = (Port == 1) ? UHCI_PORTSC1 : UHCI_PORTSC2;
    UINT16 Status = UhciInw(H, Reg);

    if (Status & UHCI_PORTSC_LSDA) {
        return USB_SPEED_LOW;
    }
    return USB_SPEED_FULL;
}

/* ==========================================================================
 * Device lifecycle
 * ======================================================================= */
STATIC INT UhciDeviceInit(UsbHcd *Base, UsbDevice *Dev) {
    UhciHcd *H = (UhciHcd*)Base;

    COMLOG("uhci: DeviceInit for port=%u speed=%u mps0=%u",
           Dev->Port, Dev->Speed, Dev->MaxPacketSize0);

    UINT8 Addr = H->Base.NextDevNum++;
    Dev->DevNum = Addr;
    if (Addr < 128) {
        MemSet(H->EpToggle[Addr], 0, sizeof(H->EpToggle[Addr]));
    }

    UhciQh *Qh = UhciAllocQh(H);
    if (!Qh) return NO_MEMORY;
    Dev->Ep0.HcPriv = Qh;

    COMLOG("uhci: sending SET_ADDRESS %u to dev@0 speed=%s mps=%u",
           Addr,
           Dev->Speed == USB_SPEED_LOW ? "LS" : "FS",
           Dev->MaxPacketSize0);

    UINT32 Pipe = UsbCreatePipe(0, 0, USB_DIR_OUT,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    INT Rc = UsbControlMsg(Dev, Pipe, USB_REQ_SET_ADDRESS,
                           USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
                           Addr, 0, NULLPTR, 0, 1000);
    if (Rc != SUCCESS) {
        COMLOG("uhci: SET_ADDRESS %u FAILED (rc=%d)", Addr, Rc);
        return Rc;
    }
    TimerMdelay(50);

    COMLOG("uhci: device addressed as %u", Addr);
    return SUCCESS;
}

STATIC INT UhciDeviceUpdateEp0(UsbHcd *Base, UsbDevice *Dev) {
    (VOID)Base; (VOID)Dev;
    return SUCCESS;
}

STATIC INT UhciDeviceConfigure(UsbHcd *Base, UsbDevice *Dev) {
    (VOID)Base; (VOID)Dev;
    return SUCCESS;
}

STATIC VOID UhciDeviceDestroy(UsbHcd *Base, UsbDevice *Dev) {
    if (Dev->Ep0.HcPriv) {
        Dev->Ep0.HcPriv = NULLPTR;
    }
    (VOID)Base;
}

/* ==========================================================================
 * Poll — process completed TDs
 * ======================================================================= */
STATIC VOID UhciProcessDoneQueue(UhciHcd *H) {
    Urb *DoneUrbs[16];
    UINT32 NDone = 0;

    UINTPTR F = SpinLockAcquireIrq(&H->Lock);

    UhciQh *Qh = H->AsyncHead ? H->AsyncHead->NextQh : NULLPTR;
    while (Qh) {
        UhciTd *Td = Qh->FirstTd;
        UhciTd *Prev = NULLPTR;
        UhciQh *NextQh = Qh->NextQh;

        while (Td) {
            UINT32 Status = Td->Status;

            if (Status & UHCI_TD_ACTIVE) {
                /* TD still in flight — stop processing this QH */
                break;
            }

            UINT32 ErrMask = UHCI_TD_STALLED | UHCI_TD_DBUFERR |
                             UHCI_TD_BABBLE  | UHCI_TD_CRCTIMEO |
                             UHCI_TD_BITSTUFF;
            UINT32 ErrBits = Status & ErrMask;

            Urb *Urb = Td->Urb;
            UhciTd *Next = Td->NextSw;

            if (Urb) {
                if (ErrBits != 0) {
                    if (ErrBits & UHCI_TD_STALLED) {
                        Urb->Status = USB_STATUS_STALL;
                        COMLOG("uhci: TD STALL");
                    } else {
                        Urb->Status = USB_STATUS_IOERR;
                        COMLOG("uhci: TD error status=0x%08X", Status);
                    }
                } else {
                    UINT32 ActLen = ((Status & UHCI_TD_ACTLEN_MASK) + 1U) & 0x7FFU;
                    if (Td->Dir == UHCI_PID_IN && ActLen > 0 &&
                        Td->VirtBuf && Urb->TransferBuffer) {
                        MemCpy((UINT8*)Urb->TransferBuffer + Td->XferOffset,
                               Td->VirtBuf, ActLen);
                    }
                    if (Td->Dir != UHCI_PID_SETUP) {
                        Urb->ActualLen += ActLen;
                        if (UsbPipeType(Urb->Pipe) != USB_EP_CONTROL) {
                            UINT8 DAddr = UsbPipeDevNum(Urb->Pipe);
                            UINT8 Ep    = UsbPipeEndpoint(Urb->Pipe);
                            UINT8 Dci   = (UINT8)(2 * Ep + (UsbPipeDirIn(Urb->Pipe) ? 1 : 0));
                            if (DAddr < 128 && Dci < 32) {
                                H->EpToggle[DAddr][Dci] ^= 1;
                            }
                        }
                    }

                    if (Td->Dir == UHCI_PID_IN && ActLen < Td->BufLen &&
                        !Td->IsLast && Qh->LastTd && Qh->LastTd != Td) {
                        UhciTd *Skip = Next;
                        while (Skip && Skip != Qh->LastTd) {
                            UhciTd *AfterSkip = Skip->NextSw;
                            if (Skip->VirtBuf && Skip->AllocSize > 0) {
                                UhciFreePhys(Skip->VirtBuf, Skip->AllocSize);
                            }
                            Skip->VirtBuf = NULLPTR;
                            Skip->AllocSize = 0;
                            Skip->Urb = NULLPTR;
                            Skip->NextSw = NULLPTR;
                            Skip->InUse = FALSE;
                            Skip = AfterSkip;
                        }
                        Next = Qh->LastTd;
                        Td->NextSw = Next;
                        Qh->Element = (UINT32)UhciPhys(Next);
                    }

                    if (Urb->Status == USB_STATUS_INPROGRESS) {
                        Urb->Status = USB_STATUS_OK;
                    }
                }

                if (Td->IsLast || (Next && Next->Urb != Urb)) {
                    if (Urb->Status == USB_STATUS_INPROGRESS) {
                        Urb->Status = USB_STATUS_OK;
                    }
                    Urb->State = URB_STATE_COMPLETE;
                    Urb->Active = FALSE;
                    if (NDone < 16) {
                        DoneUrbs[NDone++] = Urb;
                    }
                }
            }

            if (Td->VirtBuf && Td->AllocSize > 0) {
                UhciFreePhys(Td->VirtBuf, Td->AllocSize);
            }
            Td->VirtBuf = NULLPTR;
            Td->AllocSize = 0;
            Td->BufLen = 0;

            if (Prev) Prev->NextSw = Next;
            else      Qh->FirstTd = Next;
            if (!Next) Qh->LastTd = Prev;

            Td->Urb = NULLPTR;
            Td->NextSw = NULLPTR;
            Td->InUse = FALSE;
            Td = Next;
        }

        /* If QH has no more TDs, unlink from chain */
        if (!Qh->FirstTd) {
            UhciQh *Walk = H->AsyncHead;
            while (Walk && Walk->NextQh != Qh) Walk = Walk->NextQh;
            if (Walk) {
                Walk->NextQh = Qh->NextQh;
                Walk->Link = Qh->Link;
            }
            Qh->NextQh = NULLPTR;
            Qh->InUse = FALSE;
            Qh->Link = UHCI_PTR_TERM;
        }

        Qh = NextQh;
    }

    SpinLockReleaseIrq(&H->Lock, F);

    for (UINT32 I = 0; I < NDone; I++) {
        if (DoneUrbs[I]->Complete) {
            DoneUrbs[I]->Complete(DoneUrbs[I]);
        }
    }
}


STATIC VOID UhciPoll(UsbHcd *Base) {
    UhciHcd *H = (UhciHcd*)Base;
    UhciProcessDoneQueue(H);
}

/* ==========================================================================
 * URB enqueue — control
 *
 * FIX: QH must be linked into the async chain!
 * ======================================================================= */
STATIC INT UhciUrbEnqueueControl(UhciHcd *H, Urb *Urb) {
    UINT8 DevAddr = UsbPipeDevNum(Urb->Pipe);
    UINT16 MaxPkt = UsbPipeMaxPkt(Urb->Pipe);
    UINT8 Speed   = UsbPipeSpeed(Urb->Pipe);
    if (MaxPkt == 0) MaxPkt = 8;

    COMLOG("uhci: EnqueueControl dev=%u ep=%u dir=%s len=%u maxpkt=%u speed=%u",
           DevAddr, UsbPipeEndpoint(Urb->Pipe),
           UsbPipeDirIn(Urb->Pipe) ? "IN" : "OUT",
           Urb->TransferLen, MaxPkt, Speed);

    UhciQh *Qh = UhciAllocQh(H);
    if (!Qh) return NO_MEMORY;

    /* ---- SETUP TD ---- */
    UhciTd *TdSetup = UhciAllocTd(H);
    if (!TdSetup) return NO_MEMORY;

    VOID *SetupBuf = UhciAllocPhys(sizeof(UsbSetupPacket), 16, NULLPTR);
    if (!SetupBuf) return NO_MEMORY;
    MemCpy(SetupBuf, Urb->SetupPacket, sizeof(UsbSetupPacket));

    UhciTdSetupControl(TdSetup, UHCI_PID_SETUP, DevAddr, 0, 0, MaxPkt,
                       Speed, SetupBuf, sizeof(UsbSetupPacket));
    TdSetup->Dir = UHCI_PID_SETUP;
    TdSetup->Urb = Urb;
    TdSetup->AllocSize = sizeof(UsbSetupPacket);

    /* ---- DATA TDs (split into MaxPkt chunks, toggling DATA1/DATA0) ---- */
    UhciTd *FirstData = NULLPTR, *LastData = NULLPTR;
    if (Urb->TransferBuffer && Urb->TransferLen > 0) {
        VOID *DataBuf = UhciAllocPhys(Urb->TransferLen, 16, NULLPTR);
        if (!DataBuf) goto fail;

        UINT8 Pid = UsbPipeDirIn(Urb->Pipe) ? UHCI_PID_IN : UHCI_PID_OUT;
        if (!UsbPipeDirIn(Urb->Pipe)) {
            MemCpy(DataBuf, Urb->TransferBuffer, Urb->TransferLen);
        }

        UINT32 Remaining = Urb->TransferLen;
        UINT32 Off = 0;
        UINT8 Toggle = 1;

        while (Remaining > 0) {
            UINT32 Chunk = (Remaining > MaxPkt) ? MaxPkt : Remaining;
            UhciTd *Td = UhciAllocTd(H);
            if (!Td) goto fail;

            UhciTdSetupControl(Td, Pid, DevAddr, UsbPipeEndpoint(Urb->Pipe),
                               Toggle, MaxPkt, Speed, (UINT8*)DataBuf + Off, Chunk);
            Td->Dir = Pid;
            Td->Urb = Urb;
            Td->XferOffset = Off;
            Td->AllocSize = (Off == 0) ? Urb->TransferLen : 0;
            Td->BufLen = Chunk;
            if (UsbPipeDirIn(Urb->Pipe)) Td->Status |= UHCI_TD_SPD;

            if (!FirstData) FirstData = Td;
            if (LastData) {
                LastData->NextSw = Td;
                LastData->Link = (UINT32)UhciPhys(Td) | UHCI_PTR_DEPTH;
            }
            LastData = Td;

            Off += Chunk;
            Remaining -= Chunk;
            Toggle ^= 1;
        }
    }

    /* ---- STATUS TD ---- */
    UhciTd *TdStatus = UhciAllocTd(H);
    if (!TdStatus) goto fail;

    UINT8 StatusPid = UsbPipeDirIn(Urb->Pipe) ? UHCI_PID_OUT : UHCI_PID_IN;
    UhciTdSetupControl(TdStatus, StatusPid, DevAddr, 0, 1, MaxPkt,
                       Speed, NULLPTR, 0);
    TdStatus->Dir = StatusPid;
    TdStatus->Urb = Urb;
    TdStatus->IsLast = TRUE;
    TdStatus->Status |= UHCI_TD_IOC;

    /* ---- Chain TDs: SETUP -> DATA... -> STATUS ---- */
    if (FirstData) {
        TdSetup->NextSw = FirstData;
        TdSetup->Link = (UINT32)UhciPhys(FirstData) | UHCI_PTR_DEPTH;
        LastData->NextSw = TdStatus;
        LastData->Link = (UINT32)UhciPhys(TdStatus) | UHCI_PTR_DEPTH;
    } else {
        TdSetup->NextSw = TdStatus;
        TdSetup->Link = (UINT32)UhciPhys(TdStatus) | UHCI_PTR_DEPTH;
    }
    TdStatus->NextSw = NULLPTR;
    TdStatus->Link = UHCI_PTR_TERM;

    Qh->FirstTd = TdSetup;
    Qh->LastTd = TdStatus;
    Qh->Element = (UINT32)UhciPhys(TdSetup);

    Urb->HcPriv = Qh;
    UhciLinkQh(H, Qh);
    return SUCCESS;

fail:
    return NO_MEMORY;
}

/* ==========================================================================
 * URB enqueue — bulk
 * ======================================================================= */
STATIC INT UhciUrbEnqueueBulk(UhciHcd *H, Urb *Urb) {
    UINT8 DevAddr = UsbPipeDevNum(Urb->Pipe);
    UINT8 Endpt = UsbPipeEndpoint(Urb->Pipe);
    UINT16 MaxPkt = UsbPipeMaxPkt(Urb->Pipe);
    UINT8 Speed = UsbPipeSpeed(Urb->Pipe);
    UINT8 Dir = UsbPipeDirIn(Urb->Pipe) ? UHCI_PID_IN : UHCI_PID_OUT;

    UhciQh *Qh = UhciAllocQh(H);
    if (!Qh) return NO_MEMORY;

    UINT32 Remaining = Urb->TransferLen;
    VOID *BufPhys = NULLPTR;

    if (Urb->TransferLen > 0) {
        BufPhys = UhciAllocPhys(Urb->TransferLen, 16, NULLPTR);
        if (!BufPhys) return NO_MEMORY;

        if (!UsbPipeDirIn(Urb->Pipe)) {
            MemCpy(BufPhys, Urb->TransferBuffer, Urb->TransferLen);
        }
    }

    UhciTd *First = NULLPTR, *Prev = NULLPTR;
    UINT32 Off = 0;
	UINT8 Dci = (UINT8)(2 * Endpt + (UsbPipeDirIn(Urb->Pipe) ? 1 : 0));
	UINT8 Toggle = H->EpToggle[DevAddr][Dci];

    while (Remaining > 0) {
        UINT32 Chunk = Remaining > MaxPkt ? MaxPkt : Remaining;

        UhciTd *Td = UhciAllocTd(H);
        if (!Td) break;

        UhciTdSetupControl(Td, Dir, DevAddr, Endpt, Toggle, MaxPkt,
                   Speed, (UINT8*)BufPhys + Off, Chunk);

        Td->Dir = Dir;
        Td->Urb = Urb;
        Td->XferOffset = Off;
        Td->BufLen = Chunk;
        /* Only first TD owns the allocation */
        Td->AllocSize = (Off == 0) ? Urb->TransferLen : 0;
        Td->Status |= UHCI_TD_SPD;
        if (UsbPipeType(Urb->Pipe) == USB_EP_INTERRUPT) {
            Td->Status &= ~(3U << 27);
        }

        if (!First) First = Td;
        if (Prev) {
            Prev->NextSw = Td;
            Prev->Link = (UINT32)UhciPhys(Td);
        }
        Prev = Td;

        Off += Chunk;
        Remaining -= Chunk;
        Toggle ^= 1;
    }

    if (Prev) {
        Prev->IsLast = TRUE;
        Prev->Link = UHCI_PTR_TERM;
        Prev->Status |= UHCI_TD_IOC;
    }

    Qh->FirstTd = First;
    Qh->LastTd = Prev;
    Qh->Element = First ? (UINT32)UhciPhys(First) : UHCI_PTR_TERM;

    Urb->HcPriv = Qh;

    /* Link QH into async chain */
    UhciLinkQh(H, Qh);
    
    return SUCCESS;
}

STATIC INT UhciUrbEnqueue(UsbHcd *Base, Urb *Urb) {
    UhciHcd *H = (UhciHcd*)Base;
    UINT8 Type = UsbPipeType(Urb->Pipe);

    if (Type == USB_EP_CONTROL) return UhciUrbEnqueueControl(H, Urb);
    if (Type == USB_EP_BULK) return UhciUrbEnqueueBulk(H, Urb);
	if (Type == USB_EP_BULK || Type == USB_EP_INTERRUPT)
    	return UhciUrbEnqueueBulk(H, Urb);

    COMLOG("uhci: UrbEnqueue unsupported type=%u", Type);
    return NOT_SUPPORTED;
}

STATIC INT UhciUrbDequeue(UsbHcd *Base, Urb *Urb) {
    UhciHcd *H = (UhciHcd*)Base;
    if (!Urb->HcPriv) return SUCCESS;

    UhciQh *Qh = (UhciQh*)Urb->HcPriv;

    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    /* Halt the QH by setting SKIP bit in... actually UHCI doesn't have
     * a SKIP bit on QH. We invalidate Element pointer. */
    Qh->Element = UHCI_PTR_TERM;
    SpinLockReleaseIrq(&H->Lock, F);

    COMLOG("uhci: URB dequeued, QH element set to TERM");
    return SUCCESS;
}

/* ==========================================================================
 * Hub control (root hub)
 * ======================================================================= */
STATIC INT UhciHubControl(UsbHcd *Base, UINT16 Type, UINT16 Feature,
                          UINT16 Port, UINT8 *Buf, UINT16 Len) {
    UhciHcd *H = (UhciHcd*)Base;
    if (Port == 0 || Port > H->Base.NumPorts) return INCORRECT_VALUE;

    UINT16 Reg = (Port == 1) ? UHCI_PORTSC1 : UHCI_PORTSC2;

    switch (Type) {
    case HCD_GET_PORT_STATUS: {
        if (Len < 4 || !Buf) return INCORRECT_VALUE;
        UINT16 Status = UhciInw(H, Reg);
        UINT32 UsbStatus = 0;

        if (Status & UHCI_PORTSC_CCS) UsbStatus |= USB_PORT_STAT_CONNECTION;
        if (Status & UHCI_PORTSC_PE) UsbStatus |= USB_PORT_STAT_ENABLE;
        if (Status & UHCI_PORTSC_SUSPEND) UsbStatus |= USB_PORT_STAT_SUSPEND;
        if (Status & UHCI_PORTSC_PO) UsbStatus |= USB_PORT_STAT_OVERCURRENT;
        if (Status & UHCI_PORTSC_RESET) UsbStatus |= USB_PORT_STAT_RESET;
        if (Status & UHCI_PORTSC_LSDA) UsbStatus |= USB_PORT_STAT_LOW_SPEED;

        /* Change bits */
        if (Status & UHCI_PORTSC_CSC) UsbStatus |= USB_PORT_STAT_C_CONNECTION;

        *(UINT32*)Buf = UsbStatus;
        
        return SUCCESS;
    }

    case HCD_SET_PORT_FEATURE: {
        UINT16 Status = UhciInw(H, Reg);
        COMLOG("uhci: SetFeature port=%u feat=%u PORTSC=0x%04X",
               Port, Feature, Status);

        if (Feature == USB_PORT_FEAT_RESET) {
            UINT16 Clean = Status & ~(UHCI_PORTSC_CSC | (1u << 3) | (1u << 12));
            UhciOutw(H, Reg, Clean | UHCI_PORTSC_RESET);
            TimerMdelay(50);

            UhciOutw(H, Reg, Clean & ~UHCI_PORTSC_RESET);
            TimerMdelay(10);

            Status = UhciInw(H, Reg);
            UhciOutw(H, Reg, Status | UHCI_PORTSC_CSC | (1u << 3));
            TimerMdelay(2);

            Status = UhciInw(H, Reg) & ~(UHCI_PORTSC_CSC | (1u << 3));
            UhciOutw(H, Reg, Status | UHCI_PORTSC_PE);
            TimerMdelay(10);
            return SUCCESS;
        }

        if (Feature == USB_PORT_FEAT_POWER) {
            return SUCCESS;
        }

        if (Feature == USB_PORT_FEAT_ENABLE) {
            UINT16 Clean = Status & ~(UHCI_PORTSC_CSC | (1u << 3));
            UhciOutw(H, Reg, Clean | UHCI_PORTSC_PE);
            return SUCCESS;
        }

        return NOT_SUPPORTED;
    }


    case HCD_CLEAR_PORT_FEATURE: {
        UINT16 Status = UhciInw(H, Reg);
        UINT16 Base = Status & ~(UHCI_PORTSC_CSC | (1u << 3));

        if (Feature == USB_PORT_FEAT_C_CONNECTION) {
            UhciOutw(H, Reg, Base | UHCI_PORTSC_CSC);
            return SUCCESS;
        }
        if (Feature == USB_PORT_FEAT_C_ENABLE) {
            UhciOutw(H, Reg, Base | (1u << 3));
            return SUCCESS;
        }
        if (Feature == USB_PORT_FEAT_C_RESET) {
            return SUCCESS;
        }
        return NOT_SUPPORTED;
    }

    case HCD_RESET_PORT:
        return UhciPortReset(H, (UINT8)Port);
    }

    return INCORRECT_VALUE;
}

/* ==========================================================================
 * IRQ handler
 * ======================================================================= */
VOID UhciIrqHandler(VOID) {
    for (UINT32 I = 0; I < GUhciCount; I++) {
        UhciHcd *H = &GUhci[I];
        if (!H->Base.Initialized) continue;

        UINT16 Status = UhciInw(H, UHCI_USBSTS);
        if (!Status) continue;

        UhciOutw(H, UHCI_USBSTS, Status);

        if (Status & (UHCI_STS_USBINT | UHCI_STS_USBERR)) {
            UhciProcessDoneQueue(H);
        }
        if (Status & UHCI_STS_HCPERR) {
            StdErrPrintf("uhci: HOST CONTROLLER PROCESS ERROR!\n");
        }
    }
    HalIrqEoi();
}


/* ==========================================================================
 * HCD ops table
 * ======================================================================= */
STATIC CONST UsbHcdOps GUhciOps = {
    .DeviceInit      = UhciDeviceInit,
    .DeviceUpdateEp0 = UhciDeviceUpdateEp0,
    .DeviceConfigure = UhciDeviceConfigure,
    .DeviceDestroy   = UhciDeviceDestroy,
    .UrbEnqueue      = UhciUrbEnqueue,
    .UrbDequeue      = UhciUrbDequeue,
    .HubControl      = UhciHubControl,
    .Poll            = UhciPoll,
    .IrqHandler      = NULLPTR,
};

/* ==========================================================================
 * PCI probe + attach
 * ======================================================================= */
EXTERN(VOID, UhciIrqStub(VOID));

STATIC INT UhciAttach(PciDevice *Pci) {
    if (GUhciCount >= UHCI_MAX_HC) return NO_MEMORY;

    COMLOG("uhci: attaching %04x:%04x at %02x:%02x.%x",
           Pci->VendorId, Pci->DeviceId,
           Pci->Bus, Pci->Slot, Pci->Function);

    UhciHcd *H = &GUhci[GUhciCount];
    MemSet(H, 0, sizeof(*H));
    SpinLockInit(&H->Lock);

    H->Base.Ops = &GUhciOps;
    H->Base.Priv = H;

    PciEnable(Pci);
    PciEnableBusmaster(Pci);
    PciEnableIoSpace(Pci);
    PciWriteConfig(Pci, 0xC0, 0x8F00, 2);

    COMLOG("uhci: BAR4=0x%llX type=%u", Pci->Bars[4], Pci->BarTypes[4]);

    if (Pci->Bars[4] == 0 || Pci->BarTypes[4] != 2) {
        COMLOG("uhci: BAR4 not I/O space, skipping");
        return DEVICE_INVALID;
    }

    H->IoBase = (UINT16)(Pci->Bars[4] & ~0x3u);
    H->Base.MmioPhys = H->IoBase;

    COMLOG("uhci: I/O base = 0x%X", H->IoBase);

    /* Read revision and check basic functionality */
    UINT16 UsbCmd = UhciInw(H, UHCI_USBCMD);
    UINT16 UsbSts = UhciInw(H, UHCI_USBSTS);
    UINT16 UsbIntr = UhciInw(H, UHCI_USBINTR);
    COMLOG("uhci: initial USBCMD=0x%04X USBSTS=0x%04X USBINTR=0x%04X",
           UsbCmd, UsbSts, UsbIntr);

    if (UsbCmd == 0xFFFF || UsbSts == 0xFFFF) {
        COMLOG("uhci: I/O ports not responding (0xFFFF), aborting");
        return DEVICE_ERROR;
    }

    SnPrintf(H->Base.Name, sizeof(H->Base.Name), "uhci%u", GUhciCount);
    ListInit(&H->Base.Devices);

    /* Allocate frame list (4KB aligned, 4KB size) */
    H->FrameListVirt = (UINT32*)UhciAllocPhys(UHCI_FRAMELIST_SIZE * 4,
                                               UHCI_FRAMELIST_ALIGN,
                                               &H->FrameListPhys);
    if (!H->FrameListVirt) {
        COMLOG("uhci: cannot allocate frame list");
        return NO_MEMORY;
    }
    COMLOG("uhci: frame list at virt=%p phys=0x%llX",
           H->FrameListVirt, H->FrameListPhys);

    /* Allocate QH/TD pools */
    H->QhPool = (UhciQh*)UhciAllocPhys(UHCI_MAX_QH * sizeof(UhciQh), 16,
                                        &H->QhPoolPhys);
    H->TdPool = (UhciTd*)UhciAllocPhys(UHCI_MAX_TD * sizeof(UhciTd), 16,
                                        &H->TdPoolPhys);
    if (!H->QhPool || !H->TdPool) {
        COMLOG("uhci: cannot allocate QH/TD pools");
        return NO_MEMORY;
    }
    COMLOG("uhci: QH pool at phys=0x%llX, TD pool at phys=0x%llX",
           H->QhPoolPhys, H->TdPoolPhys);

    /* HC reset */
    INT Rc = UhciHcReset(H);
    if (Rc != SUCCESS) {
        COMLOG("uhci: HC reset failed (%d)", Rc);
        return Rc;
    }

    /* Verify reset */
    UsbCmd = UhciInw(H, UHCI_USBCMD);
    UsbSts = UhciInw(H, UHCI_USBSTS);
    COMLOG("uhci: after reset USBCMD=0x%04X USBSTS=0x%04X", UsbCmd, UsbSts);

    if (!(UsbSts & UHCI_STS_HCHALTED)) {
        COMLOG("uhci: WARNING controller not halted after reset");
    }

    /* Initialize frame list and async schedule */
    UhciInitFrameList(H);
    UhciInitAsyncSchedule(H);

    /* Verify frame list was written correctly */
    COMLOG("uhci: frame list[0]=0x%08X [1]=0x%08X",
           H->FrameListVirt[0], H->FrameListVirt[1]);

    H->Base.NumPorts = 2;

    /* Check port status before starting */
    for (UINT8 P = 1; P <= 2; P++) {
        UINT16 Reg = (P == 1) ? UHCI_PORTSC1 : UHCI_PORTSC2;
        UINT16 Ps = UhciInw(H, Reg);
        COMLOG("uhci: port %u initial PORTSC=0x%04X (CCS=%u PE=%u LSDA=%u)",
               P, Ps,
               (Ps & UHCI_PORTSC_CCS) ? 1 : 0,
               (Ps & UHCI_PORTSC_PE) ? 1 : 0,
               (Ps & UHCI_PORTSC_LSDA) ? 1 : 0);
    }

    /* IRQ setup */
    H->Base.Irq = Pci->InterruptLine;
    H->Base.Vector = (UINT8)(UHCI_VECTOR_BASE + GUhciCount);

    UINT32 Flags = HAL_IRQ_FLAG_LEVEL_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_LOW;
    if (HalIrqResolve(Pci->InterruptLine, &H->Base.Gsi, &Flags) != SUCCESS) {
        H->Base.Gsi = Pci->InterruptLine;
    }

    COMLOG("uhci: IRQ line=%u GSI=%u vector=0x%02X",
           H->Base.Irq, H->Base.Gsi, H->Base.Vector);

    HalIrqInstallHandler(H->Base.Vector, (VOID(*)())UhciIrqStub, 0);
    HalIrqRoute(H->Base.Gsi, H->Base.Vector,
                HalIrqGetLocalApicId(), Flags);
    HalIrqUnmask(H->Base.Gsi);

    /* Start controller */
    Rc = UhciStartController(H);
    if (Rc != SUCCESS) {
        COMLOG("uhci: start controller failed (%d)", Rc);
        return Rc;
    }

    /* Final status check */
    UsbCmd = UhciInw(H, UHCI_USBCMD);
    UsbSts = UhciInw(H, UHCI_USBSTS);
    UINT16 FrNum = UhciInw(H, UHCI_FRNUM);
    COMLOG("uhci: running USBCMD=0x%04X USBSTS=0x%04X FRNUM=%u",
           UsbCmd, UsbSts, FrNum);

    H->Initialized = TRUE;
    H->Base.Initialized = TRUE;
    
    UsbRegisterHcd(&H->Base);
    GUhciCount++;
    StdOutPrintf("uhci: attached %04x:%04x io=0x%X ports=%u irq=%u\n",
                 Pci->VendorId, Pci->DeviceId, H->IoBase,
                 H->Base.NumPorts, H->Base.Irq);

    return SUCCESS;
}

STATIC VOID UhciDisableEhciControllers(VOID) {
    for (PciDevice *Pci = PciGetFirst(); Pci; Pci = PciGetNext(Pci)) {
        if (Pci->ClassCode == 0x0C && Pci->SubClass == 0x03 && Pci->ProgIf == 0x20) {
            PciEnable(Pci);
            PciEnableMemorySpace(Pci);

            UINT32 LegSup = PciReadConfig(Pci, 0x68, 4);
            if (LegSup & (1u << 16)) {
                PciWriteConfig(Pci, 0x68, LegSup | (1u << 24), 4);
                for (INT T = 0; T < 100; T++) {
                    if (!(PciReadConfig(Pci, 0x68, 4) & (1u << 16))) break;
                    TimerMdelay(1);
                }
            }

            UINT64 MmioPhys = Pci->Bars[0] & ~0xFULL;
            if (MmioPhys) {
                volatile UINT8 *Base = (volatile UINT8 *)PhysToVirt(MmioPhys);
                UINT8 CapLen = Base[0];
                volatile UINT32 *Op = (volatile UINT32 *)(Base + CapLen);
                Op[0] &= ~1u;       /* USBCMD: Run/Stop = 0 */
                TimerMdelay(10);
                Op[0] |= (1u << 1); /* USBCMD: HCRESET */
                for (INT T = 0; T < 50; T++) {
                    if (!(Op[0] & (1u << 1))) break;
                    TimerMdelay(1);
                }
                Op[0x40 / 4] = 0;   /* CONFIGFLAG = 0 -> route to UHCI */
            }
        }
    }
}


INT UhciInit(VOID) {
    COMLOG("uhci: UhciInit starting, scanning PCI...");

    INT Found = 0;
    INT PciCount = 0;

    UhciDisableEhciControllers();

    for (PciDevice *Pci = PciGetFirst(); Pci; Pci = PciGetNext(Pci)) {
        PciCount++;

        /* Log all serial bus controllers for debugging */
        if (Pci->ClassCode == 0x0C) {
            COMLOG("uhci: PCI %02x:%02x.%x class=%02x:%02x:%02x %04x:%04x",
                   Pci->Bus, Pci->Slot, Pci->Function,
                   Pci->ClassCode, Pci->SubClass, Pci->ProgIf,
                   Pci->VendorId, Pci->DeviceId);
        }

        if (Pci->ClassCode == UHCI_CLASS_SERIAL &&
            Pci->SubClass == UHCI_SUBCLASS_USB &&
            Pci->ProgIf == UHCI_PROGIF_UHCI) {

            COMLOG("uhci: found UHCI controller %04x:%04x at %02x:%02x.%x",
                   Pci->VendorId, Pci->DeviceId,
                   Pci->Bus, Pci->Slot, Pci->Function);

            INT Rc = UhciAttach(Pci);
            if (Rc == SUCCESS) {
                Found++;
                COMLOG("uhci: attach SUCCESS");
            } else {
                COMLOG("uhci: attach FAILED (%d)", Rc);
                StdErrPrintf("uhci: attach failed (%d)\n", Rc);
            }
        }
    }

    COMLOG("uhci: PCI scan complete, %d devices checked, %d UHCI found",
           PciCount, Found);

    if (Found == 0) {
        COMLOG("uhci: no UHCI controllers found");
    }

    return Found ? SUCCESS : NOT_FOUND;
}
