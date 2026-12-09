#include <Drivers/Usb/Ohci.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Allocator.h>
#include <Drivers/Pci.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Mem/Paging.h>
#include <Usb/UsbHub.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <Asm/Mmio.h>
#include <Usb/Usb.h>
#include <Hal/Irq.h>
#include <KDriver.h>
#include <Return.h>

#define OHCI_MAX_ED  64
#define OHCI_MAX_TD  512

#define OHCI_DEBUG 0

#if OHCI_DEBUG
#define OHCI_DBG(fmt, ...) StdOutPrintf("ohci-dbg: " fmt "\n", ##__VA_ARGS__)
#define OHCI_DBG_HEX(label, val) StdOutPrintf("ohci-dbg: %s = 0x%08X\n", label, (UINT32)(val))
#else
#define OHCI_DBG(fmt, ...) do {} while(0)
#define OHCI_DBG_HEX(label, val) do {} while(0)
#endif

STATIC VOID OhciDumpTd(CONST CHAR *Tag, OhciTd *Td) {
    if (!Td) { OHCI_DBG("%s: TD=NULL", Tag); return; }
    OHCI_DBG("%s TD@%p: ctrl=0x%08X cbp=0x%08X next=0x%08X be=0x%08X",
             Tag, Td, Td->Control, Td->CurrBufPtr, Td->NextTD, Td->BufEnd);
    OHCI_DBG("  Urb=%p VirtBuf=%p AllocSize=%u",
             Td->Urb, Td->VirtBuf, Td->AllocSize);
    UINT32 CC = (Td->Control >> 28) & 0xF;
    UINT32 DP = Td->Control & OHCI_TD_DP_MASK;
    CONST CHAR *Dir = (DP == OHCI_TD_DP_SETUP) ? "SETUP" :
                      (DP == OHCI_TD_DP_IN)    ? "IN"    :
                      (DP == OHCI_TD_DP_OUT)   ? "OUT"   : "?";
    OHCI_DBG("  dir=%s CC=%u (%s)", Dir, CC,
             CC == 0 ? "NOERROR" :
             CC == 0x4 ? "STALL" :
             CC == 0x5 ? "TOPL" : "?");
}

STATIC VOID OhciDumpBuf(CONST CHAR *Tag, CONST VOID *Buf, UINT32 Len) {
    if (!Buf || Len == 0) { OHCI_DBG("%s: buf empty", Tag); return; }
    if (Len > 32) Len = 32;
    CHAR Hex[32*3 + 1];
    INT P = 0;
    for (UINT32 I = 0; I < Len; I++) {
        P += SnPrintf(Hex + P, sizeof(Hex) - P, "%02X ",
                      ((CONST UINT8*)Buf)[I]);
    }
    OHCI_DBG("%s[%u]: %s", Tag, Len, Hex);
}

/* ==========================================================================
 * MMIO helpers
 * ======================================================================= */
STATIC INLINE UINT32 OhciRead(OhciHcd *H, UINT32 Reg) {
    return MmioRead32((UINT8*)H->Mmio + Reg);
}
STATIC INLINE VOID OhciWrite(OhciHcd *H, UINT32 Reg, UINT32 Val) {
    MmioWrite32((UINT8*)H->Mmio + Reg, Val);
}

/* ==========================================================================
 * Physical memory helpers
 * ======================================================================= */
STATIC VOID *OhciAllocPhys(UINT32 Bytes, UINT32 Align, UINT64 *PhysOut) {
    UINT32 Pages = (Bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    UINT64 Phys = PhysAllocAllocateAlignedBelow(PhysAllocGet(), Pages, Align,
                                                 0x100000000ULL, NULLPTR);
    if (!Phys) return NULLPTR;
    VOID *Virt = (VOID*)PhysToVirt(Phys);
    MemSet(Virt, 0, Pages * PAGE_SIZE);
    if (PhysOut) *PhysOut = Phys;
    return Virt;
}

STATIC VOID OhciFreePhys(VOID *Virt, UINT32 Bytes) {
    if (!Virt) return;
    UINT32 Pages = (Bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    PhysAllocFreeRange(PhysAllocGet(), (VOID*)VirtToPhys((UINT64)Virt), Pages);
}

/* ==========================================================================
 * ED / TD pool
 * ======================================================================= */
STATIC OhciEd *OhciAllocEd(OhciHcd *H) {
    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    if (H->EdUsed >= OHCI_MAX_ED) {
        SpinLockReleaseIrq(&H->Lock, F);
        return NULLPTR;
    }
    OhciEd *Ed = &H->EdPool[H->EdUsed++];
    MemSet(Ed, 0, sizeof(*Ed));
    SpinLockReleaseIrq(&H->Lock, F);
    return Ed;
}

STATIC OhciTd *OhciAllocTd(OhciHcd *H) {
    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    if (H->TdUsed >= OHCI_MAX_TD) {
        SpinLockReleaseIrq(&H->Lock, F);
        return NULLPTR;
    }
    OhciTd *Td = &H->TdPool[H->TdUsed++];
    MemSet(Td, 0, sizeof(*Td));
    SpinLockReleaseIrq(&H->Lock, F);
    return Td;
}

STATIC UINT64 OhciPhys(OhciHcd *H, VOID *Ptr) {
    (VOID)H;
    return VirtToPhys((UINT64)Ptr);
}

/* ==========================================================================
 * HC reset & operational state
 * ======================================================================= */
STATIC INT OhciHcReset(OhciHcd *H) {
    OhciWrite(H, OHCI_REG_CMD_STATUS, OHCI_CMD_HCR);
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(50);
    while (OhciRead(H, OHCI_REG_CMD_STATUS) & OHCI_CMD_HCR) {
        if (TimerTicks() - Start > Timeout) return TIMEOUT;
        CpuPause();
    }
    return SUCCESS;
}

STATIC VOID OhciEdSetControl(OhciEd *Ed, UINT8 DevAddr, UINT8 EpNum,
                              UINT8 Dir, UINT8 Speed, UINT16 MaxPkt) {
    Ed->Control = (DevAddr & OHCI_ED_FA_MASK)
                | ((EpNum << OHCI_ED_EN_SHIFT) & OHCI_ED_EN_MASK)
                | ((UINT32)Dir << 11)
                | (Speed == USB_SPEED_LOW ? OHCI_ED_SPEED_LOW : 0)
                | (((UINT32)MaxPkt << OHCI_ED_MPS_SHIFT) & OHCI_ED_MPS_MASK);
}

/* ==========================================================================
 * ED list manipulation
 * ======================================================================= */
STATIC VOID OhciEdAppend(OhciEd **Head, OhciEd *Ed) {
    if (!*Head) {
        *Head = Ed;
        Ed->NextED = 0;
    } else {
        OhciEd *Last = *Head;
        while (Last->NextED) Last = (OhciEd*)PhysToVirt(Last->NextED);
        Last->NextED = (UINT32)OhciPhys(NULLPTR, Ed);
    }
}

STATIC BOOL OhciTdIsDummy(OhciTd *Td) {
    return Td && Td->Urb == NULLPTR && Td->NextSw == NULLPTR;
}

/* ==========================================================================
 * Done queue processing (WDH IRQ)
 *
 * FIX: three bugs repaired:
 *   1. Hcca->DoneHead mask: ~0x3U (OHCI 1.0 §4.3.1.2 reserves only bits 0-1)
 *   2. SETUP TD no longer corrupts Urb->ActualLen
 *   3. IN data is copied from the HC-owned DMA buffer back into
 *      Urb->TransferBuffer at the correct offset (XferOffset)
 * ======================================================================= */
STATIC VOID OhciDoneQueue(OhciHcd *H) {
    UINT32 Done = H->Hcca->DoneHead & ~0x3U;
    H->Hcca->DoneHead = 0;
    __sync_synchronize();

    OHCI_DBG("DoneQueue: head=0x%08X", Done);

    Urb *DoneUrbs[8];
    INT  NDone = 0;

    while (Done) {
        OhciTd *Td    = (OhciTd *)PhysToVirt(Done);
        UINT32  CC    = (Td->Control >> 28) & 0xF;
        UINT32  TdDir = Td->Control & OHCI_TD_DP_MASK;

        OhciTd *NextSw = Td->NextSw;
        BOOL IsLast = NextSw && OhciTdIsDummy(NextSw);

        UINT32 NextDone = Td->NextTD & ~0xFU;

        OhciDumpTd("DONE", Td);

        Urb *Urb = Td->Urb;
        if (Urb) {
            OHCI_DBG("  Urb=%p Status=%d ActualLen=%u/%u",
                     Urb, Urb->Status, Urb->ActualLen, Urb->TransferLen);

	    if (CC != 0) {
                if (CC == 0x4) {
                    /* STALL */
                    OHCI_DBG("  !!! ERROR CC=%u", CC);
                    Urb->Status = USB_STATUS_STALL;
                    if (NDone < 8) DoneUrbs[NDone++] = Urb;
                }
                else if (CC == 0x9 || CC == 0xD) {
                    OHCI_DBG("  short packet CC=%u", CC);
                    if (TdDir != OHCI_TD_DP_SETUP) {
                        UINT32 TdActual;
                        if (Td->CurrBufPtr == 0) {
                            TdActual = Td->BufLen;
                        } else {
                            UINT32 TdRemaining = Td->BufEnd - Td->CurrBufPtr + 1;
                            if (TdRemaining > Td->BufLen) TdRemaining = Td->BufLen;
                            TdActual = Td->BufLen - TdRemaining;
                        }
                        Urb->ActualLen += TdActual;

                        if (TdDir == OHCI_TD_DP_IN && TdActual > 0 &&
                            Td->VirtBuf && Urb->TransferBuffer) {
                            MemCpy((UINT8*)Urb->TransferBuffer + Td->XferOffset,
                                   Td->VirtBuf, TdActual);
                        }
                    }
                    Urb->Status = SUCCESS;
                    if (NDone < 8) DoneUrbs[NDone++] = Urb;
                }
                else {
                    OHCI_DBG("  !!! ERROR CC=%u", CC);
                    if (CC == 0x5)                 Urb->Status = USB_STATUS_TIMEOUT;
                    else                           Urb->Status = USB_STATUS_IOERR;
                    if (NDone < 8) DoneUrbs[NDone++] = Urb;
                }
            } else {
                if (TdDir != OHCI_TD_DP_SETUP && Td->BufLen > 0) {
                    UINT32 TdActual;
                    if (Td->CurrBufPtr == 0) {
                        TdActual = Td->BufLen;
                    } else {
                        UINT32 TdRemaining = Td->BufEnd - Td->CurrBufPtr + 1;
                        if (TdRemaining > Td->BufLen) TdRemaining = Td->BufLen;
                        TdActual = Td->BufLen - TdRemaining;
                    }
                    Urb->ActualLen += TdActual;

                    if (TdDir == OHCI_TD_DP_IN && TdActual > 0 &&
                        Td->VirtBuf && Urb->TransferBuffer) {
                        MemCpy((UINT8*)Urb->TransferBuffer + Td->XferOffset,
                               Td->VirtBuf, TdActual);
                    }
                }

                if (IsLast) {
                    Urb->Status = SUCCESS;
                    if (NDone < 8) DoneUrbs[NDone++] = Urb;
                }
            }
        }

        /* Free DMA buffer */
        if (Td->VirtBuf && Td->AllocSize > 0) {
            OhciFreePhys(Td->VirtBuf, Td->AllocSize);
        }
        Td->VirtBuf   = NULLPTR;
        Td->AllocSize = 0;

        Done = NextDone;
    }

    for (INT I = 0; I < NDone; I++) {
        Urb *U = DoneUrbs[I];
        if (U->Complete && U->Active) {
            U->State  = URB_STATE_COMPLETE;
            U->Active = FALSE;
            U->Complete(U);
        }
    }
}



/* ==========================================================================
 * IRQ handler
 * ======================================================================= */
VOID OhciIrq(UsbHcd *Base) {
    OhciHcd *H = (OhciHcd*)Base;
    UINT32 Status = OhciRead(H, OHCI_REG_INT_STATUS);
    if (!Status) return;

    // OHCI_DBG("IRQ status=0x%08X", Status);

    OhciWrite(H, OHCI_REG_INT_STATUS, Status);

    if (Status & OHCI_INT_WDH) {
       //  OHCI_DBG_HEX("DoneHead in HCCA", H->Hcca->DoneHead);
        UINTPTR F = SpinLockAcquireIrq(&H->Lock);
        OhciDoneQueue(H);
        SpinLockReleaseIrq(&H->Lock, F);
    }
    if (Status & OHCI_INT_UE) {
        // OHCI_DBG("!!! UNRECOVERABLE ERROR !!!");
        // OHCI_DBG_HEX("HcControl", OhciRead(H, OHCI_REG_CONTROL));
    }
}

VOID OhciIrqHandler(VOID) {
    ListHead *Pos;
    ListForEach(Pos, &GHcdList) {
        UsbHcd *Hcd = ListEntry(Pos, UsbHcd, Node);
        if (Hcd->Ops && Hcd->Ops->IrqHandler) {
            Hcd->Ops->IrqHandler(Hcd);
        }
    }
    HalIrqEoi();
}

/* ==========================================================================
 * URB enqueue — control
 *
 * FIX: BufLen and XferOffset are now set on every TD so that OhciDoneQueue
 * can compute ActualLen correctly and copy IN data to the right place.
 * ======================================================================= */
STATIC INT OhciUrbEnqueueControl(OhciHcd *H, Urb *Urb) {
    UINT8  DevNum = UsbPipeDevNum(Urb->Pipe);
    UINT16 MaxPkt = UsbPipeMaxPkt(Urb->Pipe);
    UINT8  Speed  = UsbPipeSpeed(Urb->Pipe);
    if (Speed > USB_SPEED_FULL) {
        Speed = USB_SPEED_FULL;
    }

OHCI_DBG("EnqueueControl: dev=%u ep=0 dir=%s speed=%u maxpkt=%u len=%u",
         DevNum, UsbPipeDirIn(Urb->Pipe) ? "IN" : "OUT",
         Speed, MaxPkt, Urb->TransferLen);

    OhciEd *Ed = OhciAllocEd(H);
    if (!Ed) return NO_MEMORY;
    OhciEdSetControl(Ed, DevNum, 0, 0, Speed, MaxPkt);

    /* ---- SETUP TD ---- */
    OhciTd *TdSetup = OhciAllocTd(H);
    if (!TdSetup) return NO_MEMORY;

    UsbSetupPacket *SetupBuf = (UsbSetupPacket*)OhciAllocPhys(sizeof(*SetupBuf), 16, NULLPTR);
    if (!SetupBuf) return NO_MEMORY;
    *SetupBuf = *Urb->SetupPacket;

    TdSetup->Control    = OHCI_TD_DP_SETUP | OHCI_TD_DT_DATA0 | OHCI_TD_DI_NOINT;
    TdSetup->CurrBufPtr = (UINT32)OhciPhys(H, SetupBuf);
    TdSetup->BufEnd     = TdSetup->CurrBufPtr + sizeof(*SetupBuf) - 1;
    TdSetup->Urb        = Urb;
    TdSetup->VirtBuf    = SetupBuf;
    TdSetup->AllocSize  = sizeof(*SetupBuf);
    TdSetup->BufLen     = 0;            /* SETUP does not count toward ActualLen */
    TdSetup->XferOffset = 0;

    /* ---- DATA TD (optional) ---- */
    OhciTd *TdData = NULLPTR;
    VOID   *DataPhys = NULLPTR;

    if (Urb->TransferBuffer && Urb->TransferLen > 0) {
        TdData = OhciAllocTd(H);
        if (!TdData) goto fail;

        DataPhys = OhciAllocPhys(Urb->TransferLen, 16, NULLPTR);
        if (!DataPhys) goto fail;

        UINT32 Dir = UsbPipeDirIn(Urb->Pipe) ? OHCI_TD_DP_IN : OHCI_TD_DP_OUT;

        /* For OUT, pre-load the DMA buffer with the caller's data */
        if (!UsbPipeDirIn(Urb->Pipe)) {
            MemCpy(DataPhys, Urb->TransferBuffer, Urb->TransferLen);
        }

        if (TdData) {
    	    TdData->Control = Dir | OHCI_TD_BUFFER_ROUNDING | OHCI_TD_DT_TOGGLE | OHCI_TD_DI_NOINT;
	}
        TdData->CurrBufPtr = (UINT32)OhciPhys(H, DataPhys);
        TdData->BufEnd     = TdData->CurrBufPtr + Urb->TransferLen - 1;
        TdData->Urb        = Urb;
        TdData->VirtBuf    = DataPhys;
        TdData->AllocSize  = Urb->TransferLen;
        TdData->BufLen     = Urb->TransferLen;
        TdData->XferOffset = 0;          /* control has only one DATA TD */
    }

    /* ---- STATUS TD (zero-length, opposite direction) ---- */
    OhciTd *TdStatus = OhciAllocTd(H);
    if (!TdStatus) goto fail;

    UINT32 StatusDir = UsbPipeDirIn(Urb->Pipe) ? OHCI_TD_DP_OUT : OHCI_TD_DP_IN;
    TdStatus->Control    = StatusDir | OHCI_TD_DT_TOGGLE | OHCI_TD_DI_SET(1);
    TdStatus->CurrBufPtr = 0;
    TdStatus->BufEnd     = 0;
    TdStatus->Urb        = Urb;
    TdStatus->VirtBuf    = NULLPTR;
    TdStatus->AllocSize  = 0;
    TdStatus->BufLen     = 0;            /* zero-length — no ActualLen update */
    TdStatus->XferOffset = 0;

    OhciTd *TdDummy = OhciAllocTd(H);
    if (!TdDummy) goto fail;
    TdDummy->Control    = OHCI_TD_DP_OUT | OHCI_TD_DT_DATA0 | OHCI_TD_DI_NOINT;
    TdDummy->CurrBufPtr = 0;
    TdDummy->BufEnd     = 0;
    TdDummy->Urb        = NULLPTR;
    TdDummy->VirtBuf    = NULLPTR;
    TdDummy->AllocSize  = 0;
    TdDummy->BufLen     = 0;
    TdDummy->XferOffset = 0;
    TdDummy->NextSw     = NULLPTR;
    TdDummy->NextTD     = 0;

    /* ---- Chain: SETUP → DATA? → STATUS ---- */
    TdSetup->NextSw  = TdData ? TdData : TdStatus;
    TdSetup->NextTD  = TdData ? (UINT32)OhciPhys(H, TdData)
                              : (UINT32)OhciPhys(H, TdStatus);
    if (TdData) {
    	TdData->NextSw = TdStatus;
    	TdData->NextTD = (UINT32)OhciPhys(H, TdStatus);
    }
    TdStatus->NextSw = TdDummy;
    TdStatus->NextTD = (UINT32)OhciPhys(H, TdDummy);

    Ed->HeadP = (UINT32)OhciPhys(H, TdSetup);
    Ed->TailP = (UINT32)OhciPhys(H, TdDummy);

    OHCI_DBG("EnqueueControl: dev=%u ep=0 dir=%s speed=%u maxpkt=%u len=%u",
             UsbPipeDevNum(Urb->Pipe),
             UsbPipeDirIn(Urb->Pipe) ? "IN" : "OUT",
             UsbPipeSpeed(Urb->Pipe), UsbPipeMaxPkt(Urb->Pipe),
             Urb->TransferLen);
    OhciDumpTd("SETUP",  TdSetup);
    if (TdData) OhciDumpTd("DATA", TdData);
    OhciDumpTd("STATUS", TdStatus);

    Urb->HcPriv = Ed;

    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    OhciEdAppend(&H->ControlHead, Ed);
    OhciWrite(H, OHCI_REG_CTRL_HEAD, (UINT32)OhciPhys(H, H->ControlHead));
    SpinLockReleaseIrq(&H->Lock, F);

    OhciWrite(H, OHCI_REG_CMD_STATUS, OHCI_CMD_CLF);
    return SUCCESS;

fail:
    return NO_MEMORY;
}

/* ==========================================================================
 * URB enqueue — bulk
 *
 * FIX: every TD now carries its own VirtBuf (pointing at its slice of the
 * DMA buffer), BufLen (its chunk size), and XferOffset (where in the
 * caller's TransferBuffer the data belongs).  AllocSize is >0 only for
 * the first TD — that is the one responsible for freeing the allocation.
 * ======================================================================= */
STATIC INT OhciUrbEnqueueBulk(OhciHcd *H, Urb *Urb) {
    UINT8  DevNum = UsbPipeDevNum(Urb->Pipe);
    UINT8  Ep     = UsbPipeEndpoint(Urb->Pipe);
    UINT16 MaxPkt = UsbPipeMaxPkt(Urb->Pipe);
    UINT8  Speed  = UsbPipeSpeed(Urb->Pipe);
    UINT32 Dir    = UsbPipeDirIn(Urb->Pipe) ? OHCI_TD_DP_IN : OHCI_TD_DP_OUT;

    OhciEd *Ed = OhciAllocEd(H);
    if (!Ed) return NO_MEMORY;
    OhciEdSetControl(Ed, DevNum, Ep,
                     Dir == OHCI_TD_DP_IN ? 2 : 1, Speed, MaxPkt);

    UINT32 Remaining = Urb->TransferLen;
    VOID  *BufPhys   = NULLPTR;

    if (Urb->TransferLen > 0) {
        BufPhys = OhciAllocPhys(Urb->TransferLen, 16, NULLPTR);
        if (!BufPhys) return NO_MEMORY;

        /* For OUT, pre-load the DMA buffer */
        if (!UsbPipeDirIn(Urb->Pipe)) {
            MemCpy(BufPhys, Urb->TransferBuffer, Urb->TransferLen);
        }
    }

    OhciTd *First = NULLPTR, *Prev = NULLPTR;
    UINT32  Off   = 0;

    while (Remaining > 0) {
        UINT32 Chunk = Remaining > MaxPkt ? MaxPkt : Remaining;
        OhciTd *Td   = OhciAllocTd(H);
        if (!Td) break;

        Td->Control    = Dir | OHCI_TD_BUFFER_ROUNDING | OHCI_TD_DT_TOGGLE | OHCI_TD_DI_NOINT;
        Td->CurrBufPtr = (UINT32)OhciPhys(H, (UINT8*)BufPhys + Off);
        Td->BufEnd     = Td->CurrBufPtr + Chunk - 1;
        Td->Urb        = Urb;
        Td->NextSw     = NULLPTR;

        /* Every TD gets a VirtBuf pointing at its own slice */
        Td->VirtBuf    = (UINT8*)BufPhys + Off;
        /* Only the first TD owns the allocation */
        Td->AllocSize  = (Off == 0) ? Urb->TransferLen : 0;
        Td->BufLen     = Chunk;
        Td->XferOffset = Off;

        if (!First) First = Td;
        if (Prev)   Prev->NextSw = Td;
        Prev = Td;

        Off        += Chunk;
        Remaining  -= Chunk;
    }

    if (Prev) {
        /* Request interrupt on the last TD */
        Prev->Control = (Prev->Control & ~OHCI_TD_DI_MASK) | OHCI_TD_DI_SET(1);
        Prev->NextTD  = 0;
    }

    Ed->HeadP = First ? (UINT32)OhciPhys(H, First) : 0;
    Ed->TailP = Prev  ? (UINT32)OhciPhys(H, Prev)  : 0;
    Urb->HcPriv = Ed;

    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    OhciEdAppend(&H->BulkHead, Ed);
    OhciWrite(H, OHCI_REG_BULK_HEAD, (UINT32)OhciPhys(H, H->BulkHead));
    SpinLockReleaseIrq(&H->Lock, F);

    OhciWrite(H, OHCI_REG_CMD_STATUS, OHCI_CMD_BLF);
    return SUCCESS;
}

STATIC INT OhciUrbEnqueue(UsbHcd *Base, Urb *Urb) {
    OhciHcd *H = (OhciHcd*)Base;
    UINT8 Type = UsbPipeType(Urb->Pipe);
    if (Type == USB_EP_CONTROL) return OhciUrbEnqueueControl(H, Urb);
    if (Type == USB_EP_BULK)    return OhciUrbEnqueueBulk(H, Urb);
    return NOT_SUPPORTED;
}

STATIC INT OhciUrbDequeue(UsbHcd *Base, Urb *Urb) {
    OhciHcd *H = (OhciHcd*)Base;
    if (!Urb->HcPriv) return SUCCESS;
    OhciEd *Ed = (OhciEd*)Urb->HcPriv;
    UINTPTR F = SpinLockAcquireIrq(&H->Lock);
    Ed->Control |= OHCI_ED_SKIP;   /* HALT the ED */
    SpinLockReleaseIrq(&H->Lock, F);
    return SUCCESS;
}

/* ==========================================================================
 * Hub control (root hub)
 * ======================================================================= */
STATIC INT OhciHubControl(UsbHcd *Base, UINT16 Type, UINT16 Feature,
                           UINT16 Port, UINT8 *Buf, UINT16 Len) {
    OhciHcd *H = (OhciHcd*)Base;
    if (Port == 0 || Port > H->Base.NumPorts) return INCORRECT_VALUE;
    UINT32 Reg = OHCI_REG_PORT_STATUS(Port - 1);

    OHCI_DBG("HubControl type=%u feat=%u port=%u", Type, Feature, Port);

    switch (Type) {
    case HCD_GET_PORT_STATUS:
        if (Len >= 4) *(UINT32*)Buf = OhciRead(H, Reg);
        OHCI_DBG_HEX("port status", *(UINT32*)Buf);
        return SUCCESS;
    case HCD_SET_PORT_FEATURE:
       OHCI_DBG("SET_FEATURE %u on port %u", Feature, Port);
        if (Feature == USB_PORT_FEAT_RESET) OhciWrite(H, Reg, OHCI_PORT_PRS);
        else if (Feature == USB_PORT_FEAT_POWER) OhciWrite(H, Reg, OHCI_PORT_PPS);
        return SUCCESS;
    case HCD_CLEAR_PORT_FEATURE:
        if (Feature == USB_PORT_STAT_C_CONNECTION) OhciWrite(H, Reg, OHCI_PORT_CSC);
        return SUCCESS;
    case HCD_RESET_PORT:
        OHCI_DBG("RESET_PORT %u", Port);
        OhciWrite(H, Reg, OHCI_PORT_PRS);
        TimerMdelay(50);
        OhciWrite(H, Reg, OHCI_PORT_PRS | OHCI_PORT_PRSC);
        OHCI_DBG_HEX("port status after reset", OhciRead(H, Reg));
        return SUCCESS;
    }
    return INCORRECT_VALUE;
}

/* ==========================================================================
 * HCD ops table
 * ======================================================================= */
STATIC CONST UsbHcdOps GOhciOps = {
    .Init             = NULLPTR,
    .Destroy          = NULLPTR,
    .UrbEnqueue       = OhciUrbEnqueue,
    .UrbDequeue       = OhciUrbDequeue,
    .EndpointEnable   = NULLPTR,
    .EndpointDisable  = NULLPTR,
    .HubStatusData    = NULLPTR,
    .HubControl       = OhciHubControl,
    .AddressDevice    = NULLPTR,
    .ResetPort        = NULLPTR,
    .IrqHandler       = OhciIrq,
};

/* ==========================================================================
 * PCI probe + attach
 * ======================================================================= */
STATIC INT OhciAttach(PciDevice *Pci) {
    OhciHcd *H = (OhciHcd*)MemoryAllocate(sizeof(OhciHcd));
    if (!H) return NO_MEMORY;
    MemSet(H, 0, sizeof(*H));
    SpinLockInit(&H->Lock);

    H->Base.Ops      = &GOhciOps;
    H->Base.Priv     = H;

    PciEnable(Pci);
    PciEnableBusmaster(Pci);
    PciEnableMemorySpace(Pci);

    if (Pci->Bars[0] == 0 || Pci->BarTypes[0] != 0) {
        MemoryFree(H);
        return DEVICE_INVALID;
    }
    H->MmioPhys = Pci->Bars[0] & ~0xFULL;
    H->Mmio     = (VOID*)PhysToVirt(H->MmioPhys);
    H->Base.MmioBase = H->Mmio;
    H->Base.MmioPhys = H->MmioPhys;

    StrnCpy(H->Base.Name, "OHCI0", sizeof(H->Base.Name) - 1);
    ListInit(&H->Base.Devices);

    /* Allocate HCCA */
    H->Hcca = (OhciHcca*)OhciAllocPhys(sizeof(OhciHcca), 256, &H->HccaPhys);
    if (!H->Hcca) { MemoryFree(H); return NO_MEMORY; }

    /* Allocate Periodic Head (dummy ED for IntTable) */
    H->PeriodicHead = (OhciEd*)OhciAllocPhys(sizeof(OhciEd), 16, &H->PeriodicHeadPhys);
    if (!H->PeriodicHead) { MemoryFree(H); return NO_MEMORY; }
    H->PeriodicHead->Control = OHCI_ED_SKIP;

    UINT32 PeriodicPhys = (UINT32)H->PeriodicHeadPhys;
    for (INT I = 0; I < 32; I++) {
        H->Hcca->IntTable[I] = PeriodicPhys;
    }

    /* Allocate ED/TD pools */
    H->EdPool = (OhciEd*)OhciAllocPhys(OHCI_MAX_ED * sizeof(OhciEd), 16, &H->EdPoolPhys);
    H->TdPool = (OhciTd*)OhciAllocPhys(OHCI_MAX_TD * sizeof(OhciTd), 16, &H->TdPoolPhys);
    if (!H->EdPool || !H->TdPool) { MemoryFree(H); return NO_MEMORY; }

    /* HC reset */
    INT Rc = OhciHcReset(H);
    if (Rc != SUCCESS) { MemoryFree(H); return Rc; }

OHCI_DBG("HC reset OK");
OHCI_DBG_HEX("HcControl before", OhciRead(H, OHCI_REG_CONTROL));
OHCI_DBG_HEX("HcCmdStatus",      OhciRead(H, OHCI_REG_CMD_STATUS));
OHCI_DBG_HEX("HcRevision",       OhciRead(H, OHCI_REG_REVISION));
OHCI_DBG_HEX("RhDescA (ports)",  OhciRead(H, OHCI_REG_RH_DESC_A));
OHCI_DBG_HEX("HccaPhys",         (UINT32)H->HccaPhys);

    /* Program HCCA, frame interval, periodic start */
    OhciWrite(H, OHCI_REG_HCCA, (UINT32)H->HccaPhys);

    /*
     * FIX: correct FSMPS calculation per OHCI 1.0 spec §5.4.
     *   FrameInterval = 12000 - 1 = 11999
     *   FSMPS = (FrameInterval * 6 / 7) - 2048 = 8239 = 0x202F
     */
    UINT32 FrameInterval = 11999;
    UINT32 FsmPs = (FrameInterval * 6 / 7) - 2048;  // 8239 = 0x202F
OHCI_DBG("Writing FM_INTERVAL: FI=%u FSMPS=0x%X (combined=0x%08X)",
         FrameInterval, FsmPs, (FsmPs << 16) | FrameInterval);
    OhciWrite(H, OHCI_REG_FM_INTERVAL, (FsmPs << 16) | FrameInterval);
OHCI_DBG_HEX("FM_INTERVAL readback", OhciRead(H, OHCI_REG_FM_INTERVAL));

    OhciWrite(H, OHCI_REG_PERIODIC_START, 0x2A2F);
    OhciWrite(H, OHCI_REG_CTRL_HEAD, 0);
    OhciWrite(H, OHCI_REG_BULK_HEAD, 0);
    OhciWrite(H, OHCI_REG_INT_STATUS, 0xFFFFFFFFu);
    OhciWrite(H, OHCI_REG_INT_ENABLE,
              OHCI_INT_WDH | OHCI_INT_RHSC | OHCI_INT_UE | OHCI_INT_MIE);

    /* Operational state */
    UINT32 Ctrl = OhciRead(H, OHCI_REG_CONTROL);
    Ctrl &= ~OHCI_CTRL_HCFS_MASK;
    Ctrl |= OHCI_CTRL_HCFS_OPER | OHCI_CTRL_CLE | OHCI_CTRL_BLE | OHCI_CTRL_PLE;
    Ctrl |= 2;   /* CBSR = 2:1 bulk:control */
    OhciWrite(H, OHCI_REG_CONTROL, Ctrl);

    /* Read port count */
    UINT32 RhDescA = OhciRead(H, OHCI_REG_RH_DESC_A);
    H->Base.NumPorts = (UINT8)(RhDescA & 0xFF);

    /* Power on all ports */
    for (UINT32 P = 0; P < H->Base.NumPorts; P++) {
        OhciWrite(H, OHCI_REG_PORT_STATUS(P), OHCI_PORT_PPS);
    }
    TimerMdelay(100);

    /* IRQ */
    H->Base.Irq    = Pci->InterruptLine;
    H->Base.Vector = 0x75;
    UINT32 Flags   = HAL_IRQ_FLAG_LEVEL_TRIGGERED | HAL_IRQ_FLAG_ACTIVE_HIGH;
    if (HalIrqResolve(Pci->InterruptLine, &H->Base.Gsi, &Flags) != SUCCESS) {
        H->Base.Gsi = Pci->InterruptLine;
    }

    EXTERN(VOID, OhciIrqStub(VOID));
    HalIrqInstallHandler(H->Base.Vector, (VOID(*)())OhciIrqStub, 0);
    HalIrqRoute(H->Base.Gsi, H->Base.Vector,
                HalIrqGetLocalApicId(), Flags);
    HalIrqUnmask(H->Base.Gsi);

    StdOutPrintf("ohci: irq gsi=%u vector=%u\n", H->Base.Gsi, H->Base.Vector);

    H->Initialized = TRUE;
    UsbRegisterHcd(&H->Base);

    StdOutPrintf("ohci: attached %04x:%04x mmio=0x%llx ports=%u\n",
                 Pci->VendorId, Pci->DeviceId, H->MmioPhys, H->Base.NumPorts);
    return SUCCESS;
}

INT OhciInit(VOID) {
    INT Found = 0;
    PciDevice *Pci = PciGetFirst();
    while (Pci) {
        if (Pci->ClassCode == OHCI_CLASS_SERIAL &&
            Pci->SubClass  == OHCI_SUBCLASS_USB &&
            Pci->ProgIf    == OHCI_PROGIF_OHCI) {
            INT Rc = OhciAttach(Pci);
            if (Rc == SUCCESS) Found++;
            else StdErrPrintf("ohci: attach failed (%d)\n", Rc);
        }
        Pci = PciGetNext(Pci);
    }
    return Found ? SUCCESS : NOT_FOUND;
}