#include <Drivers/Ps2/Ps2Mouse.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Time/Timer.h>
#include <Usb/UsbHid.h>
#include <Gui/Cursor.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <SpinLock.h>
#include <Usb/Usb.h>
#include <Return.h>
#include <Gdl.h>

/* ==========================================================================
 * Globals
 * ======================================================================= */
STATIC HidMouse GHidMice[HID_MOUSE_MAX];
STATIC UINT32   GHidMouseCount = 0;
STATIC BOOL     GHidMouseReady = FALSE;

/* ==========================================================================
 * Parser: Push/Pop stack frame (Global state only)
 * ======================================================================= */
typedef struct {
    UINT16 UsagePage;
    INT32  LogicalMin, LogicalMax;
    INT32  PhysicalMin, PhysicalMax;
    INT32  UnitExponent;
    UINT32 Unit;
    UINT8  ReportSize, ReportCount, ReportId;
} HidGlobalFrame;

STATIC VOID HidMouseProcessReport(HidMouse *Hid, CONST UINT8 *Report, UINT32 Len);

/* ==========================================================================
 * Parser: add one field to the descriptor
 * ======================================================================= */
STATIC VOID HidAddField(HidReportDesc *Out,
                        UINT16 UsagePage, UINT16 Usage,
                        INT32 LogicalMin, INT32 LogicalMax,
                        UINT8 ReportSize, UINT8 ReportCount,
                        UINT16 BitOffset, UINT8 ReportId, UINT8 ReportType,
                        UINT8 Flags) {
    if (Out->FieldCount >= HID_MAX_FIELDS) return;
    HidField *F = &Out->Fields[Out->FieldCount++];
    MemSet(F, 0, sizeof(*F));
    F->UsagePage    = UsagePage;
    F->Usage        = Usage;
    F->LogicalMin   = LogicalMin;
    F->LogicalMax   = LogicalMax;
    F->ReportSize   = ReportSize;
    F->ReportCount  = ReportCount;
    F->BitOffset    = BitOffset;
    F->ReportId     = ReportId;
    F->ReportType   = ReportType;
    F->Flags        = Flags;

    /* Track mouse-specific fields (Input reports only, non-constant) */
    if (ReportType == 1 && !(Flags & HID_FIELD_IS_CONSTANT)) {
        if (UsagePage == HID_USAGE_PAGE_GENERIC) {
            if (Usage == HID_USAGE_X && !Out->HasX) {
                Out->HasX = TRUE;
                Out->XFieldIdx = (UINT8)(Out->FieldCount - 1);
                Out->XMin = LogicalMin;
                Out->XMax = LogicalMax;
                Out->IsAbsolute = !(Flags & HID_FIELD_IS_RELATIVE);
            } else if (Usage == HID_USAGE_Y && !Out->HasY) {
                Out->HasY = TRUE;
                Out->YFieldIdx = (UINT8)(Out->FieldCount - 1);
                Out->YMin = LogicalMin;
                Out->YMax = LogicalMax;
            } else if (Usage == HID_USAGE_WHEEL && !Out->HasWheel) {
                Out->HasWheel = TRUE;
                Out->WheelFieldIdx = (UINT8)(Out->FieldCount - 1);
            }
        } else if (UsagePage == HID_USAGE_PAGE_BUTTON) {
            if (!Out->HasButtons) {
                Out->HasButtons = TRUE;
                Out->ButtonFieldIdx = (UINT8)(Out->FieldCount - 1);
            }
            Out->ButtonCount++;
        }
    }
}

STATIC VOID HidProcessMainItem(HidReportDesc *Out,
                               UINT8 ReportType, UINT32 ItemFlags,
                               UINT16 GlobalUsagePage,
                               INT32 LogicalMin, INT32 LogicalMax,
                               UINT8 ReportSize, UINT8 ReportCount,
                               UINT8 ReportId,
                               UINT16 (*BitOffsetPerId)[4],
                               CONST UINT32 *Usages, UINT8 UsageCount,
                               UINT32 UsageMin, UINT32 UsageMax,
                               BOOL HasUsageRange) {
    BOOL IsConstant = (ItemFlags & HID_FLAG_CONSTANT) != 0;
    BOOL IsVariable = (ItemFlags & HID_FLAG_VARIABLE) != 0;
    BOOL IsRelative = (ItemFlags & HID_FLAG_RELATIVE) != 0;
    BOOL HasNull    = (ItemFlags & HID_FLAG_NULL_STATE) != 0;

    UINT8 Idx = (ReportId < HID_MAX_REPORT_IDS) ? ReportId : 0;
    UINT8 RType = (ReportType >= 1 && ReportType <= 3) ? ReportType : 1;
    UINT16 *CurOffset = &BitOffsetPerId[Idx][RType];

    /* Build field flags */
    UINT8 FieldFlags = 0;
    if (IsConstant) FieldFlags |= HID_FIELD_IS_CONSTANT;
    if (IsVariable) FieldFlags |= HID_FIELD_IS_VARIABLE;
    if (IsRelative) FieldFlags |= HID_FIELD_IS_RELATIVE;
    if (HasNull)    FieldFlags |= HID_FIELD_HAS_NULL_STATE;

    if (IsVariable) {
        UINT32 Expanded[HID_MAX_LOCAL_USAGES * 2];
        UINT8  ExpCount = 0;

        if (UsageCount > 0) {
            for (UINT8 I = 0; I < UsageCount && ExpCount < (sizeof(Expanded) / sizeof(Expanded[0])); I++)
                Expanded[ExpCount++] = Usages[I];
        } else if (HasUsageRange && UsageMin <= UsageMax) {
            for (UINT32 U = UsageMin; U <= UsageMax && ExpCount < (sizeof(Expanded) / sizeof(Expanded[0])); U++)
                Expanded[ExpCount++] = U;
        }

        for (UINT8 I = 0; I < ReportCount; I++) {
            UINT32 FullUsage;
            if (I < ExpCount) {
                FullUsage = Expanded[I];
            } else if (ExpCount > 0) {
                FullUsage = Expanded[ExpCount - 1];
            } else {
                FullUsage = ((UINT32)GlobalUsagePage << 16);
            }

            UINT16 FieldPage  = (UINT16)(FullUsage >> 16);
            UINT16 FieldUsage = (UINT16)(FullUsage & 0xFFFF);

            if (IsConstant) {
                *CurOffset += ReportSize;
            } else {
                HidAddField(Out, FieldPage, FieldUsage,
                            LogicalMin, LogicalMax,
                            ReportSize, 1, *CurOffset, ReportId, ReportType,
                            FieldFlags);
                *CurOffset += ReportSize;
            }
        }
    } else {
        /* Array */
        if (IsConstant) {
            *CurOffset += (UINT16)(ReportSize * ReportCount);
        } else {
            UINT16 FieldPage  = HasUsageRange ? (UINT16)(UsageMin >> 16) : GlobalUsagePage;
            UINT16 FieldUsage = HasUsageRange ? (UINT16)(UsageMin & 0xFFFF) : 0;
            UINT8 ArrayFlags = FieldFlags | HID_FIELD_IS_ARRAY;
            HidAddField(Out, FieldPage, FieldUsage,
                        LogicalMin, LogicalMax,
                        ReportSize, ReportCount, *CurOffset, ReportId, ReportType,
                        ArrayFlags);
            *CurOffset += (UINT16)(ReportSize * ReportCount);
        }
    }
}

/* ==========================================================================
 * Parser: main entry point
 * ======================================================================= */
INT HidParseReportDescriptor(CONST UINT8 *Data, UINT32 Len, HidReportDesc *Out) {
    if (!Data || !Out || Len == 0) RETURN(INCORRECT_VALUE);
    MemSet(Out, 0, sizeof(*Out));

    /* Global state */
    UINT16 UsagePage = 0;
    INT32  LogicalMin = 0, LogicalMax = 0;
    INT32  PhysicalMin = 0, PhysicalMax = 0;
    INT32  UnitExponent = 0;
    UINT32 Unit = 0;
    UINT8  ReportSize = 0, ReportCount = 0, ReportId = 0;

    /* Local state */
    UINT32 Usages[HID_MAX_LOCAL_USAGES];
    UINT8  UsageCount = 0;
    UINT32 UsageMin = 0, UsageMax = 0;
    BOOL   HasUsageRange = FALSE;

    /* Collection tracking: parse fields only inside Generic Desktop -> Mouse */
    BOOL  InMouseCollection = FALSE;
    UINT8 CollectionDepth = 0;
    UINT8 MouseCollectionDepth = 0;

    /* Push/Pop stack (Global only) */
    HidGlobalFrame Stack[HID_MAX_PUSH_POP];
    INT StackPtr = 0;

    /* Bit offset per (ReportId, ReportType) */
    UINT16 BitOffsetPerId[HID_MAX_REPORT_IDS][4];
    MemSet(BitOffsetPerId, 0, sizeof(BitOffsetPerId));

    UINT32 Pos = 0;
    while (Pos < Len) {
        UINT8 Prefix = Data[Pos++];

        /* Long item */
        if (Prefix == 0xFE) {
            if (Pos + 2 > Len) break;
            UINT8 DataSize = Data[Pos++];
            Pos++;  /* Long item tag */
            if (Pos + DataSize > Len) break;
            Pos += DataSize;
            continue;
        }

        /* Short item: decode size */
        UINT8 SizeCode = Prefix & 0x03;
        UINT8 Size = (SizeCode == 3) ? 4 : SizeCode;   /* 3 -> 4 bytes */
        UINT8 Type = (Prefix >> 2) & 0x03;
        UINT8 Tag  = (Prefix >> 4) & 0x0F;

        if (Pos + Size > Len) break;
        CONST UINT8 *ItemData = &Data[Pos];
        Pos += Size;

        /* Parse value: signed and unsigned */
        INT32  SignedVal = 0;
        UINT32 UnsignedVal = 0;
        if (Size == 1) {
            UnsignedVal = ItemData[0];
            SignedVal   = (INT32)(INT8)ItemData[0];
        } else if (Size == 2) {
            UnsignedVal = (UINT32)(ItemData[0] | ((UINT32)ItemData[1] << 8));
            SignedVal   = (INT32)(INT16)UnsignedVal;
        } else if (Size == 4) {
            UnsignedVal = (UINT32)(ItemData[0] | ((UINT32)ItemData[1] << 8) |
                         ((UINT32)ItemData[2] << 16) | ((UINT32)ItemData[3] << 24));
            SignedVal   = (INT32)UnsignedVal;
        }

        switch (Type) {
        case HID_ITEM_TYPE_MAIN:
            switch (Tag) {
            case HID_MAIN_INPUT:
            case HID_MAIN_OUTPUT:
            case HID_MAIN_FEATURE: {
                UINT8 ReportType = (UINT8)(Tag - HID_MAIN_INPUT + 1);
                HidProcessMainItem(Out, ReportType, UnsignedVal,
                                   UsagePage, LogicalMin, LogicalMax,
                                   ReportSize, ReportCount, ReportId,
                                   BitOffsetPerId,
                                   Usages, UsageCount, UsageMin, UsageMax,
                                   HasUsageRange);
                UsageCount = 0;
                UsageMin = 0;
                UsageMax = 0;
                HasUsageRange = FALSE;
                break;
            }
            case HID_MAIN_COLLECTION:
            case HID_MAIN_END_COLLECTION:
                UsageCount = 0;
                UsageMin = 0;
                UsageMax = 0;
                HasUsageRange = FALSE;
                break;
            }
            break;


        case HID_ITEM_TYPE_GLOBAL:
            switch (Tag) {
            case HID_GLOBAL_USAGE_PAGE:
                UsagePage = (UINT16)UnsignedVal;
                break;
            case HID_GLOBAL_LOGICAL_MIN:
                LogicalMin = SignedVal;
                break;
            case HID_GLOBAL_LOGICAL_MAX: {
                LogicalMax = SignedVal;
                if (LogicalMin >= 0 && LogicalMax < LogicalMin) {
                    LogicalMax = (INT32)UnsignedVal;
                }
                break;
            }
            case HID_GLOBAL_PHYSICAL_MIN:  PhysicalMin  = SignedVal; break;
            case HID_GLOBAL_PHYSICAL_MAX:  PhysicalMax  = SignedVal; break;
            case HID_GLOBAL_UNIT_EXPONENT: UnitExponent = SignedVal; break;
            case HID_GLOBAL_UNIT:          Unit         = UnsignedVal; break;
            case HID_GLOBAL_REPORT_SIZE:   ReportSize   = (UINT8)UnsignedVal; break;
            case HID_GLOBAL_REPORT_ID:
                ReportId = (UINT8)UnsignedVal;
                if (ReportId != 0) {
                    Out->HasReportId = TRUE;
                    if (ReportId > Out->MaxReportId)
                        Out->MaxReportId = ReportId;
                }
                break;
            case HID_GLOBAL_REPORT_COUNT:  ReportCount  = (UINT8)UnsignedVal; break;
            case HID_GLOBAL_PUSH:
                if (StackPtr < HID_MAX_PUSH_POP) {
                    Stack[StackPtr].UsagePage    = UsagePage;
                    Stack[StackPtr].LogicalMin   = LogicalMin;
                    Stack[StackPtr].LogicalMax   = LogicalMax;
                    Stack[StackPtr].PhysicalMin  = PhysicalMin;
                    Stack[StackPtr].PhysicalMax  = PhysicalMax;
                    Stack[StackPtr].UnitExponent = UnitExponent;
                    Stack[StackPtr].Unit         = Unit;
                    Stack[StackPtr].ReportSize   = ReportSize;
                    Stack[StackPtr].ReportCount  = ReportCount;
                    Stack[StackPtr].ReportId     = ReportId;
                    StackPtr++;
                }
                break;
            case HID_GLOBAL_POP:
                if (StackPtr > 0) {
                    StackPtr--;
                    UsagePage    = Stack[StackPtr].UsagePage;
                    LogicalMin   = Stack[StackPtr].LogicalMin;
                    LogicalMax   = Stack[StackPtr].LogicalMax;
                    PhysicalMin  = Stack[StackPtr].PhysicalMin;
                    PhysicalMax  = Stack[StackPtr].PhysicalMax;
                    UnitExponent = Stack[StackPtr].UnitExponent;
                    Unit         = Stack[StackPtr].Unit;
                    ReportSize   = Stack[StackPtr].ReportSize;
                    ReportCount  = Stack[StackPtr].ReportCount;
                    ReportId     = Stack[StackPtr].ReportId;
                }
                break;
            }
            break;

        case HID_ITEM_TYPE_LOCAL:
            switch (Tag) {
            case HID_LOCAL_USAGE:
                if (UsageCount < HID_MAX_LOCAL_USAGES) {
                    if (Size == 4) {
                        Usages[UsageCount++] = UnsignedVal;
                    } else {
                        Usages[UsageCount++] = ((UINT32)UsagePage << 16) | (UnsignedVal & 0xFFFF);
                    }
                }
                break;
            case HID_LOCAL_USAGE_MIN:
                UsageMin = (Size == 4) ? UnsignedVal : (((UINT32)UsagePage << 16) | (UnsignedVal & 0xFFFF));
                HasUsageRange = TRUE;
                break;
            case HID_LOCAL_USAGE_MAX:
                UsageMax = (Size == 4) ? UnsignedVal : (((UINT32)UsagePage << 16) | (UnsignedVal & 0xFFFF));
                HasUsageRange = TRUE;
                break;
            }
            break;
        }
    }

    /* Compute report size specifically for the Mouse Report ID */
    UINT8 MouseRepId = (Out->HasX && Out->Fields[Out->XFieldIdx].ReportId < HID_MAX_REPORT_IDS)
                     ? Out->Fields[Out->XFieldIdx].ReportId : 0;
    UINT16 MaxBits = BitOffsetPerId[MouseRepId][1];
    if (Out->HasReportId && MouseRepId != 0) MaxBits += 8;
    Out->ReportSizeBits  = MaxBits;
    Out->ReportSizeBytes = (MaxBits + 7) / 8;

    RETURN(SUCCESS);
}

/* ==========================================================================
 * Extractor: read a field value from a report
 * ======================================================================= */
INT32 HidExtractField(CONST UINT8 *Report, UINT32 ReportLen, CONST HidField *F) {
    if (!Report || !F || ReportLen == 0) return 0;

    UINT16 BitOff = F->BitOffset;
    if (F->ReportId != 0) BitOff += 8;   /* Skip Report ID byte */

    UINT8  ByteOff   = BitOff / 8;
    UINT8  BitShift  = BitOff % 8;
    UINT8  Bits      = F->ReportSize;

    if (Bits == 0 || Bits > 32) return 0;
    if (ByteOff >= ReportLen) return 0;

    /* Read up to 4 bytes */
    UINT32 Val = 0;
    for (UINT8 I = 0; I < 4 && (ByteOff + I) < ReportLen; I++) {
        Val |= ((UINT32)Report[ByteOff + I]) << (I * 8);
    }

    /* Shift and mask */
    Val >>= BitShift;
    UINT32 Mask = (Bits >= 32) ? 0xFFFFFFFF : ((1U << Bits) - 1);
    Val &= Mask;

    /* Sign extension */
    if (F->LogicalMin < 0 && Bits < 32) {
        UINT32 SignBit = 1U << (Bits - 1);
        if (Val & SignBit) {
            Val |= ~Mask;
        }
    }

    /* Null State check */
    if ((F->Flags & HID_FIELD_HAS_NULL_STATE) &&
        ((INT32)Val < F->LogicalMin || (INT32)Val > F->LogicalMax)) {
        return 0;   /* Neutral / nothing pressed */
    }

    return (INT32)Val;
}

STATIC VOID HidMouseIrqComplete(Urb *U) {
    HidMouse *Hid = (HidMouse *)U->Context;
    if (!Hid || !Hid->Active) return;

    if (U->Status == USB_STATUS_OK && U->ActualLen > 0) {
        HidMouseProcessReport(Hid, Hid->ReportBuf, U->ActualLen);
    } else if (U->Status != USB_STATUS_OK && U->Status != USB_STATUS_CANCELED) {
        // StdWarnPrintf("hid: irq urb error (%d)\n", U->Status);
    }

    if (Hid->Active) {
        UINT32 XferLen = (Hid->MaxPacket > 0 && Hid->MaxPacket <= sizeof(Hid->ReportBuf))
                       ? Hid->MaxPacket : Hid->Desc.ReportSizeBytes;
        U->TransferBuffer = Hid->ReportBuf;
        U->TransferLen    = XferLen;
        UsbSubmitUrb(U);
    }

}


/* ==========================================================================
 * Mouse driver: probe
 * ======================================================================= */
STATIC INT HidMouseProbe(UsbDevice *Dev, UsbInterface *Intf) {
    if (!Dev || !Intf) RETURN(NO_OBJECT);

    UsbHostIface *Hi = &Intf->Altsetting[Intf->CurAltsetting];

    /* Check class */
    if (Hi->Desc.bInterfaceClass != HID_CLASS) RETURN(NOT_SUPPORTED);

    /* Find interrupt IN endpoint */
    UsbEndpoint *IntInEp = NULLPTR;
    for (UINT32 I = 0; I < Hi->NumEndpoints; I++) {
        UsbEndpoint *Ep = &Hi->Endpoints[I];
        if (Ep->Type == USB_EP_INTERRUPT &&
            (Ep->Desc.bEndpointAddress & 0x80) != 0) {
            IntInEp = Ep;
            break;
        }
    }
    if (!IntInEp) {
        RETURN(NOT_SUPPORTED);
    }

    /* Read HID Report Descriptor BEFORE allocating a mouse slot */
    UINT8 DescBuf[512];
    UINT32 Pipe = UsbCreatePipe(Dev->DevNum, 0, USB_DIR_IN,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    INT Rc = UsbControlMsg(Dev, Pipe, USB_REQ_GET_DESCRIPTOR,
                           USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_INTERFACE,
                           (UINT16)((HID_DT_REPORT << 8) | 0),
                           Hi->Desc.bInterfaceNumber,
                           DescBuf, sizeof(DescBuf), 1000);
    if (Rc < 0) {
        UsbLog("hid: GET_REPORT_DESCRIPTOR failed (%d)\n", Rc);
        RETURN(Rc);
    }

    /* Parse into local struct first */
    HidReportDesc ParsedDesc;
    Rc = HidParseReportDescriptor(DescBuf, (UINT32)Rc, &ParsedDesc);
    if (Rc != SUCCESS) {
        UsbLog("hid: report descriptor parse failed (%d)\n", Rc);
        RETURN(Rc);
    }

    /* Not a mouse (e.g. keyboard or consumer control interface) — exit without leaking a slot */
    if (!ParsedDesc.HasX || !ParsedDesc.HasY) {
        RETURN(NOT_SUPPORTED);
    }

    /* Boot protocol mice are always relative */
    if (Hi->Desc.bInterfaceSubClass == HID_SUBCLASS_BOOT &&
        Hi->Desc.bInterfaceProtocol == HID_PROTOCOL_MOUSE) {
        ParsedDesc.IsAbsolute = FALSE;
    }

    UINT32 Quirks = HidLookupQuirks(Dev->Descriptor.idVendor,
                                    Dev->Descriptor.idProduct);
    if (Quirks & HID_QUIRK_ALWAYS_RELATIVE) {
        ParsedDesc.IsAbsolute = FALSE;
    } else if (Quirks & HID_QUIRK_ALWAYS_ABSOLUTE) {
        ParsedDesc.IsAbsolute = TRUE;
    }

    /* Now find a free slot in GHidMice */
    HidMouse *Hid = NULLPTR;
    UINT32 SlotIdx = 0;
    for (UINT32 I = 0; I < HID_MOUSE_MAX; I++) {
        if (!GHidMice[I].Active && GHidMice[I].Dev == NULLPTR) {
            Hid = &GHidMice[I];
            SlotIdx = I;
            break;
        }
    }
    if (!Hid) {
        UsbLog("hid: too many HID mice\n");
        RETURN(NO_MEMORY);
    }

    MemSet(Hid, 0, sizeof(HidMouse));
    SpinLockInit(&Hid->Lock);
    Hid->Desc      = ParsedDesc;
    Hid->Dev       = Dev;
    Hid->Intf      = Intf;
    Hid->IntInEp   = IntInEp;
    Hid->MaxPacket = IntInEp->MaxPacket;
    Hid->Interval  = IntInEp->Interval;
    Hid->PipeIn    = UsbCreatePipe(Dev->DevNum,
                                   IntInEp->Desc.bEndpointAddress & 0x0F,
                                   USB_DIR_IN,
                                   Dev->Speed,
                                   Hid->MaxPacket,
                                   USB_EP_INTERRUPT);

    UsbLog("hid: mouse dev=%u report=%u bytes, %s, buttons=%u%s\n",
                 Dev->DevNum, Hid->Desc.ReportSizeBytes,
                 Hid->Desc.IsAbsolute ? "absolute" : "relative",
                 Hid->Desc.ButtonCount,
                 Hid->Desc.HasReportId ? " (has report ID)" : "");

    if (!(Quirks & HID_QUIRK_NO_INIT_REPORTS)) {
        Rc = UsbControlMsg(Dev, Pipe, HID_REQ_SET_IDLE,
                           USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE,
                           0, Hi->Desc.bInterfaceNumber,
                           NULLPTR, 0, 1000);
        if (Rc < 0 && Rc != USB_STATUS_STALL) {
            UsbLog("hid: SET_IDLE failed (%d), continuing\n", Rc);
        }
    }

    Hid->IrqUrb = UsbAllocUrb(0);
    if (!Hid->IrqUrb) {
        Hid->Dev = NULLPTR;
        UsbLog("hid: failed to allocate IRQ URB\n");
        RETURN(NO_MEMORY);
    }

    UINT32 XferLen = (Hid->MaxPacket > 0 && Hid->MaxPacket <= sizeof(Hid->ReportBuf))
                   ? Hid->MaxPacket : Hid->Desc.ReportSizeBytes;

    Hid->IrqUrb->Dev            = Dev;
    Hid->IrqUrb->Pipe           = Hid->PipeIn;
    Hid->IrqUrb->TransferBuffer = Hid->ReportBuf;
    Hid->IrqUrb->TransferLen    = XferLen;
    Hid->IrqUrb->Complete       = HidMouseIrqComplete;
    Hid->IrqUrb->Context        = Hid;

    Hid->Active      = TRUE;
    Hid->IsAbsolute  = Hid->Desc.IsAbsolute;
    Hid->LastX       = 0;
    Hid->LastY       = 0;
    Hid->LastButtons = 0;

    Rc = UsbSubmitUrb(Hid->IrqUrb);
    if (Rc != SUCCESS) {
        Hid->Active = FALSE;
        Hid->Dev = NULLPTR;
        UsbFreeUrb(Hid->IrqUrb);
        Hid->IrqUrb = NULLPTR;
        UsbLog("hid: failed to submit IRQ URB (%d)\n", Rc);
        RETURN(Rc);
    }

    Intf->DriverPriv = Hid;
    if (SlotIdx >= GHidMouseCount) {
        GHidMouseCount = SlotIdx + 1;
    }

    UsbLog("hid: mouse %u initialized\n", Dev->DevNum);
    RETURN(SUCCESS);
}

/* ==========================================================================
 * Mouse driver: disconnect
 * ======================================================================= */
STATIC VOID HidMouseDisconnect(UsbDevice *Dev, UsbInterface *Intf) {
    if (!Intf || !Intf->DriverPriv) return;
    HidMouse *Hid = (HidMouse *)Intf->DriverPriv;
    Hid->Active = FALSE;
    if (Hid->IrqUrb) {
        UsbUnlinkUrb(Hid->IrqUrb);
        UsbFreeUrb(Hid->IrqUrb);
        Hid->IrqUrb = NULLPTR;
    }
    Hid->Dev = NULLPTR;
    Hid->Intf = NULLPTR;
    UsbLog("hid: mouse dev=%u disconnected\n", Dev->DevNum);
    Intf->DriverPriv = NULLPTR;
}


/* ==========================================================================
 * Mouse driver: process one report
 * ======================================================================= */
STATIC VOID HidMouseProcessReport(HidMouse *Hid, CONST UINT8 *Report, UINT32 Len) {
    if (!Hid || !Report || Len == 0) return;

    if (Hid->Desc.HasReportId) {
        UINT8 ExpectedId = Hid->Desc.Fields[Hid->Desc.XFieldIdx].ReportId;
        if (Report[0] != ExpectedId) {
            return;
        }
    }

    /* Extract X */
    INT32 X = 0;
    if (Hid->Desc.HasX) {
        HidField *F = &Hid->Desc.Fields[Hid->Desc.XFieldIdx];
        X = HidExtractField(Report, Len, F);
    }

    /* Extract Y */
    INT32 Y = 0;
    if (Hid->Desc.HasY) {
        HidField *F = &Hid->Desc.Fields[Hid->Desc.YFieldIdx];
        Y = HidExtractField(Report, Len, F);
    }

    /* Extract buttons */
    UINT8 Buttons = 0;
    if (Hid->Desc.HasButtons) {
        for (UINT8 I = 0; I < Hid->Desc.ButtonCount && I < 8; I++) {
            HidField *F = &Hid->Desc.Fields[Hid->Desc.ButtonFieldIdx + I];
            INT32 Val = HidExtractField(Report, Len, F);
            if (Val) Buttons |= (1 << I);
        }
    }

    /* Extract wheel (optional) */
    INT32 Wheel = 0;
    if (Hid->Desc.HasWheel) {
        HidField *F = &Hid->Desc.Fields[Hid->Desc.WheelFieldIdx];
        Wheel = HidExtractField(Report, Len, F);
    }

    /* Button state change */
    BOOL LeftNow    = (Buttons & 0x01) != 0;
    BOOL RightNow   = (Buttons & 0x02) != 0;
    BOOL MiddleNow  = (Buttons & 0x04) != 0;
    BOOL LeftPrev   = (Hid->LastButtons & 0x01) != 0;
    BOOL RightPrev  = (Hid->LastButtons & 0x02) != 0;
    BOOL MiddlePrev = (Hid->LastButtons & 0x04) != 0;

    /* Absolute positioning (USB Tablet / Touchscreen) */
    if (Hid->IsAbsolute) {
        UINT32 ScreenW = GdlGetWidth();
        UINT32 ScreenH = GdlGetHeight();
        if (ScreenW == 0) ScreenW = 1024;
        if (ScreenH == 0) ScreenH = 768;

        INT64 RangeX = (INT64)Hid->Desc.XMax - (INT64)Hid->Desc.XMin + 1;
        INT64 RangeY = (INT64)Hid->Desc.YMax - (INT64)Hid->Desc.YMin + 1;
        if (RangeX <= 0) RangeX = 1;
        if (RangeY <= 0) RangeY = 1;

        INT32 ScaledX = (INT32)(((INT64)X - (INT64)Hid->Desc.XMin) * (INT64)ScreenW / RangeX);
        INT32 ScaledY = (INT32)(((INT64)Y - (INT64)Hid->Desc.YMin) * (INT64)ScreenH / RangeY);

        BOOL PosChanged = (ScaledX != Hid->LastX || ScaledY != Hid->LastY);
        BOOL BtnChanged = (LeftNow != LeftPrev || RightNow != RightPrev || MiddleNow != MiddlePrev);

        if (PosChanged || BtnChanged || Wheel != 0) {
            if (PosChanged) {
                MouseCursorSetPosition(ScaledX, ScaledY);
                Hid->LastX = ScaledX;
                Hid->LastY = ScaledY;
            }
            Hid->LastButtons = Buttons;

            MouseEvent Event;
            MemSet(&Event, 0, sizeof(Event));
            Event.DeltaX       = 0;
            Event.DeltaY       = 0;
            Event.DeltaZ       = Wheel;
            Event.LeftButton   = LeftNow;
            Event.RightButton  = RightNow;
            Event.MiddleButton = MiddleNow;

            /* Wake up kcursor thread, update buttons, ConsoleSelection and \Device\Mouse */
            MouseCursorHandler(&Event, NULLPTR);
        }
        return;
    }

    /* Relative positioning (standard mouse) */
    Hid->LastButtons = Buttons;

    if (X != 0 || Y != 0 ||
        LeftNow != LeftPrev || RightNow != RightPrev || MiddleNow != MiddlePrev || Wheel != 0) {
        MouseEvent Event;
        MemSet(&Event, 0, sizeof(Event));
        Event.DeltaX       = X;
        Event.DeltaY       = -Y;   /* Cursor.c subtracts DeltaY, so negate it here */
        Event.DeltaZ       = Wheel;
        Event.LeftButton   = LeftNow;
        Event.RightButton  = RightNow;
        Event.MiddleButton = MiddleNow;

        MouseCursorHandler(&Event, NULLPTR);
    }
}

/* ==========================================================================
 * Mouse driver: poll one device
 * ======================================================================= */
STATIC VOID HidMousePollOne(HidMouse *Hid) {
    if (!Hid || !Hid->Active || !Hid->Dev || !Hid->Dev->Hcd) return;
    UsbHcd *Hcd = Hid->Dev->Hcd;
    if (Hcd->Ops && Hcd->Ops->Poll) {
        Hcd->Ops->Poll(Hcd);
    }
}

/* ==========================================================================
 * Public: poll all HID mice
 * ======================================================================= */
VOID UsbHidMousePollAll(VOID) {
    for (UINT32 I = 0; I < GHidMouseCount; I++) {
        HidMousePollOne(&GHidMice[I]);
    }
}

/* ==========================================================================
 * Driver struct
 * ======================================================================= */
STATIC UsbDriver HidMouseDriver = {
    .Name       = "hid-mouse",
    .IdTable    = (CONST UsbDeviceId[]){
        { .bDeviceClass = HID_CLASS, .bDeviceSubClass = HID_SUBCLASS_BOOT, .bDeviceProtocol = HID_PROTOCOL_MOUSE },
        { .bDeviceClass = HID_CLASS },
        { 0, 0, 0, 0, 0 }
    },
    .Probe      = HidMouseProbe,
    .Disconnect = HidMouseDisconnect,
};

/* ==========================================================================
 * Init
 * ======================================================================= */
INT UsbHidMouseInit(VOID) {
    if (GHidMouseReady) return SUCCESS;

    MemSet(GHidMice, 0, sizeof(GHidMice));
    GHidMouseCount = 0;

    INT Rc = UsbRegisterDriver(&HidMouseDriver);
    if (Rc != SUCCESS) {
        StdErrPrintf("hid: failed to register driver (%d)\n", Rc);
        RETURN(Rc);
    }

    GHidMouseReady = TRUE;
    StdOutPrintf("hid: mouse driver initialized\n");
    RETURN(SUCCESS);
}
