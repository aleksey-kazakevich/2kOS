#include <Drivers/Disk/DiskMgr.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Usb/UsbHub.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <SysDevice.h>
#include <SpinLock.h>
#include <Usb/Usb.h>
#include <KDriver.h>
#include <Return.h>

/* ==========================================================================
 * BOT constants (USB Mass Storage Class, Bulk-Only Transport, USB MSC 1.0)
 * ======================================================================= */
#define BOT_MAX_DEVICES         16
#define BOT_MAX_LUNS            16
#define BOT_GET_MAX_LUN         0xFE
#define BOT_RESET               0xFF
#define BOT_CBW_SIGNATURE       0x43425355U   /* "USBC" */
#define BOT_CSW_SIGNATURE       0x53425355U   /* "USBs" */
#define BOT_TIMEOUT_MS          5000
#define BOT_DATA_TIMEOUT_MS     10000
#define BOT_CHUNK_SECTORS       64            /* max sectors per single R/W */

/* CSW status */
#define BOT_CSW_STATUS_PASSED   0x00
#define BOT_CSW_STATUS_FAILED   0x01
#define BOT_CSW_STATUS_PHASE    0x02

/* SCSI opcodes */
#define SCSI_TEST_UNIT_READY    0x00
#define SCSI_REQUEST_SENSE      0x03
#define SCSI_INQUIRY            0x12
#define SCSI_MODE_SENSE_6       0x1A
#define SCSI_START_STOP_UNIT    0x1B
#define SCSI_PREVENT_ALLOW      0x1E
#define SCSI_READ_CAPACITY_10   0x25
#define SCSI_READ_10            0x28
#define SCSI_WRITE_10           0x2A
#define SCSI_SYNCHRONIZE_CACHE  0x35
#define SCSI_READ_CAPACITY_16   0x9E

/* Sense keys */
#define SENSE_NO_SENSE          0x00
#define SENSE_NOT_READY         0x02
#define SENSE_MEDIUM_ERROR      0x03
#define SENSE_UNIT_ATTENTION    0x06

/* ASC/ASCQ we care about */
#define ASC_MEDIUM_NOT_PRESENT  0x3A

/* ==========================================================================
 * On-wire structures
 * ======================================================================= */
typedef struct ATTRIBUTE(packed) {
    UINT32 Signature;
    UINT32 Tag;
    UINT32 DataTransferLength;
    UINT8  Flags;           /* bit 7: 0=OUT, 1=IN */
    UINT8  Lun;             /* bits 3..0 */
    UINT8  CbLength;        /* 1..16 */
    UINT8  Cb[16];
} BotCbw;

typedef struct ATTRIBUTE(packed) {
    UINT32 Signature;
    UINT32 Tag;
    UINT32 DataResidue;
    UINT8  Status;
} BotCsw;

typedef struct ATTRIBUTE(packed) {
    UINT8  DeviceType;      /* bits 4..0 */
    UINT8  Removable;       /* bit 7 */
    UINT8  Version;
    UINT8  ResponseDataFmt; /* bits 5..0 */
    UINT8  AdditionalLen;
    UINT8  Reserved[3];
    CHAR   Vendor[8];
    CHAR   Product[16];
    CHAR   Revision[4];
} ScsiInquiryData;

/* ==========================================================================
 * Per-LUN state
 * ======================================================================= */
typedef struct {
    UINT32 BlockSize;
    UINT64 TotalBlocks;
    BOOL   Valid;
    BOOL   MediaPresent;
    CHAR   DiskName[DRIVE_NAME_MAX];
    Disk  *DiskObj;
} BotLun;

/* ==========================================================================
 * Per-device state
 * ======================================================================= */
typedef struct {
    UsbDevice    *Dev;
    UsbInterface *Intf;
    UINT32        PipeIn;
    UINT32        PipeOut;
    UINT8         EpInNum;
    UINT8         EpOutNum;
    UINT16        EpInMaxPkt;
    UINT16        EpOutMaxPkt;
    UINT32        Tag;
    UINT8         MaxLun;
    SpinLock      Lock;
    BOOL          Ready;
    BOOL          Disconnected;
    BotLun        Luns[BOT_MAX_LUNS];
    SysDevice    *SysDev;
    KDriver      *Driver;
} BotDev;

STATIC BotDev  GBot[BOT_MAX_DEVICES];
STATIC UINT32  GBotCount = 0;
STATIC UINT32  GBotDiskIndex = 0;

/* ==========================================================================
 * BOT transport: send CBW + optional data + receive CSW
 * ======================================================================= */
STATIC INT BotSendCbw(BotDev *B, BotCbw *Cbw) {
    UINT32 Actual = 0;
    INT Rc = UsbBulkMsg(B->Dev, B->PipeOut, Cbw, sizeof(BotCbw),
                        &Actual, BOT_TIMEOUT_MS);
    if (Rc != USB_STATUS_OK) return Rc;
    if (Actual != sizeof(BotCbw)) return IO_ERROR;
    return SUCCESS;
}

STATIC INT BotRecvCsw(BotDev *B, BotCsw *Csw) {
    UINT32 Actual = 0;
    INT Rc = UsbBulkMsg(B->Dev, B->PipeIn, Csw, sizeof(BotCsw),
                        &Actual, BOT_TIMEOUT_MS);
    if (Rc == USB_STATUS_STALL) {
        /* Endpoint halted — try to recover via bulk reset + clear halt. */
        UsbClearHalt(B->Dev, B->EpInNum | 0x80);
        Rc = UsbBulkMsg(B->Dev, B->PipeIn, Csw, sizeof(BotCsw),
                        &Actual, BOT_TIMEOUT_MS);
    }
    if (Rc != USB_STATUS_OK) return Rc;
    if (Actual != sizeof(BotCsw)) return IO_ERROR;
    if (Csw->Signature != BOT_CSW_SIGNATURE) return IO_ERROR;
    if (Csw->Tag != 0) {
        /* Tag is validated by caller */
    }
    return SUCCESS;
}

STATIC INT BotDataIn(BotDev *B, VOID *Buf, UINT32 Len, UINT32 *ActualOut) {
    if (!Buf || Len == 0) { if (ActualOut) *ActualOut = 0; return SUCCESS; }
    UINT32 Actual = 0;
    INT Rc = UsbBulkMsg(B->Dev, B->PipeIn, Buf, (INT)Len,
                        &Actual, BOT_DATA_TIMEOUT_MS);
    if (Rc == USB_STATUS_STALL) {
        UsbClearHalt(B->Dev, B->EpInNum | 0x80);
        Rc = UsbBulkMsg(B->Dev, B->PipeIn, Buf, (INT)Len,
                        &Actual, BOT_DATA_TIMEOUT_MS);
    }
    if (ActualOut) *ActualOut = Actual;
    return Rc;
}

STATIC INT BotDataOut(BotDev *B, CONST VOID *Buf, UINT32 Len, UINT32 *ActualOut) {
    if (!Buf || Len == 0) { if (ActualOut) *ActualOut = 0; return SUCCESS; }
    UINT32 Actual = 0;
    INT Rc = UsbBulkMsg(B->Dev, B->PipeOut, (VOID *)Buf, (INT)Len,
                        &Actual, BOT_DATA_TIMEOUT_MS);
    if (Rc == USB_STATUS_STALL) {
        UsbClearHalt(B->Dev, B->EpOutNum);
        Rc = UsbBulkMsg(B->Dev, B->PipeOut, (VOID *)Buf, (INT)Len,
                        &Actual, BOT_DATA_TIMEOUT_MS);
    }
    if (ActualOut) *ActualOut = Actual;
    return Rc;
}

/* Full BOT transaction: CBW -> optional data -> CSW.
 * Returns CSW status (0=pass, 1=fail, 2=phase) or negative on transport error. */
STATIC INT BotTransaction(BotDev *B, UINT8 Lun, CONST UINT8 *Cdb, UINT8 CdbLen,
                          VOID *DataBuf, UINT32 DataLen, BOOL DataIn,
                          UINT32 *OutResidue) {
    if (!B || !B->Ready || B->Disconnected) return DEVICE_INVALID;
    if (!Cdb || CdbLen == 0 || CdbLen > 16) return INCORRECT_VALUE;

    BotCbw Cbw;
    MemSet(&Cbw, 0, sizeof(Cbw));
    Cbw.Signature = BOT_CBW_SIGNATURE;
    Cbw.Tag = ++B->Tag;
    if (Cbw.Tag == 0) Cbw.Tag = 1;
    Cbw.DataTransferLength = DataLen;
    Cbw.Flags = DataIn ? 0x80 : 0x00;
    Cbw.Lun = Lun & 0x0F;
    Cbw.CbLength = CdbLen;
    MemCpy(Cbw.Cb, Cdb, CdbLen);

    INT Rc = BotSendCbw(B, &Cbw);
    if (Rc != SUCCESS) return Rc;

    /* Data phase */
    UINT32 DataActual = 0;
    if (DataLen > 0 && DataBuf) {
        if (DataIn) {
            Rc = BotDataIn(B, DataBuf, DataLen, &DataActual);
        } else {
            Rc = BotDataOut(B, DataBuf, DataLen, &DataActual);
        }
        if (Rc != USB_STATUS_OK && Rc != SUCCESS) {
            /* Drain CSW even on data error to reset the state machine. */
            BotCsw Csw;
            BotRecvCsw(B, &Csw);
            return Rc;
        }
    }

    /* CSW phase */
    BotCsw Csw;
    MemSet(&Csw, 0, sizeof(Csw));
    Rc = BotRecvCsw(B, &Csw);
    if (Rc != SUCCESS) return Rc;
    if (Csw.Tag != Cbw.Tag) return IO_ERROR;
    if (OutResidue) *OutResidue = Csw.DataResidue;
    return (INT)Csw.Status;
}

/* ==========================================================================
 * BOT bulk-only mass storage reset (class-specific request)
 * ======================================================================= */
STATIC INT BotMassStorageReset(BotDev *B) {
    UINT32 Pipe = UsbCreatePipe(B->Dev->DevNum, 0, USB_DIR_OUT,
                                B->Dev->Speed, B->Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    return UsbControlMsg(B->Dev, Pipe, BOT_RESET,
                         USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE,
                         0, B->Intf->Altsetting[0].Desc.bInterfaceNumber,
                         NULLPTR, 0, 1000);
}

/* ==========================================================================
 * GET MAX LUN
 * ======================================================================= */
STATIC INT BotGetMaxLun(BotDev *B, UINT8 *OutMaxLun) {
    UINT8 Lun = 0;
    UINT32 Pipe = UsbCreatePipe(B->Dev->DevNum, 0, USB_DIR_IN,
                                B->Dev->Speed, B->Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    INT Rc = UsbControlMsg(B->Dev, Pipe, BOT_GET_MAX_LUN,
                           USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_INTERFACE,
                           0, B->Intf->Altsetting[0].Desc.bInterfaceNumber,
                           &Lun, 1, 1000);
    /* STALL on GET_MAX_LUN means single LUN (LUN 0). */
    if (Rc == USB_STATUS_STALL || Rc < 0) {
        if (OutMaxLun) *OutMaxLun = 0;
        return SUCCESS;
    }
    if (OutMaxLun) *OutMaxLun = Lun & 0x0F;
    return SUCCESS;
}

/* ==========================================================================
 * SCSI commands
 * ======================================================================= */
STATIC INT BotTestUnitReady(BotDev *B, UINT8 Lun) {
    UINT8 Cdb[6] = { SCSI_TEST_UNIT_READY, 0, 0, 0, 0, 0 };
    INT Rc = BotTransaction(B, Lun, Cdb, 6, NULLPTR, 0, FALSE, NULLPTR);
    return (Rc == BOT_CSW_STATUS_PASSED) ? SUCCESS : IO_ERROR;
}

STATIC INT BotRequestSense(BotDev *B, UINT8 Lun,
                           UINT8 *OutKey, UINT8 *OutAsc, UINT8 *OutAscq) {
    UINT8 Cdb[6] = { SCSI_REQUEST_SENSE, 0, 0, 0, 18, 0 };
    UINT8 Sense[18];
    MemSet(Sense, 0, sizeof(Sense));
    UINT32 Residue = 0;
    INT Rc = BotTransaction(B, Lun, Cdb, 6, Sense, 18, TRUE, &Residue);
    if (Rc != BOT_CSW_STATUS_PASSED && Rc != SUCCESS) return IO_ERROR;
    if (OutKey)  *OutKey  = Sense[2] & 0x0F;
    if (OutAsc)  *OutAsc  = Sense[12];
    if (OutAscq) *OutAscq = Sense[13];
    return SUCCESS;
}

STATIC INT BotInquiry(BotDev *B, UINT8 Lun, ScsiInquiryData *Out) {
    UINT8 Cdb[6] = { SCSI_INQUIRY, 0, 0, 0, 36, 0 };
    UINT8 Resp[36];
    MemSet(Resp, 0, sizeof(Resp));
    INT Rc = BotTransaction(B, Lun, Cdb, 6, Resp, 36, TRUE, NULLPTR);
    if (Rc != BOT_CSW_STATUS_PASSED && Rc != SUCCESS) return IO_ERROR;
    if (Out) MemCpy(Out, Resp, sizeof(ScsiInquiryData));
    return SUCCESS;
}

STATIC INT BotReadCapacity10(BotDev *B, UINT8 Lun,
                             UINT32 *OutLastLba, UINT32 *OutBlockSize) {
    UINT8 Cdb[10] = { SCSI_READ_CAPACITY_10, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    UINT8 Resp[8];
    MemSet(Resp, 0, sizeof(Resp));
    INT Rc = BotTransaction(B, Lun, Cdb, 10, Resp, 8, TRUE, NULLPTR);
    if (Rc != BOT_CSW_STATUS_PASSED && Rc != SUCCESS) return IO_ERROR;
    UINT32 LastLba = ((UINT32)Resp[0] << 24) | ((UINT32)Resp[1] << 16) |
                     ((UINT32)Resp[2] << 8)  |  (UINT32)Resp[3];
    UINT32 BlkSize = ((UINT32)Resp[4] << 24) | ((UINT32)Resp[5] << 16) |
                     ((UINT32)Resp[6] << 8)  |  (UINT32)Resp[7];
    if (BlkSize == 0 || BlkSize > 8192) BlkSize = 512;
    if (OutLastLba)   *OutLastLba   = LastLba;
    if (OutBlockSize) *OutBlockSize = BlkSize;
    return SUCCESS;
}

STATIC INT BotStartStopUnit(BotDev *B, UINT8 Lun, BOOL Start, BOOL LoEj) {
    UINT8 Cdb[6] = { SCSI_START_STOP_UNIT, 0, 0, 0, 0, 0 };
    Cdb[4] = (Start ? 0x01 : 0x00) | (LoEj ? 0x02 : 0x00);
    INT Rc = BotTransaction(B, Lun, Cdb, 6, NULLPTR, 0, FALSE, NULLPTR);
    return (Rc == BOT_CSW_STATUS_PASSED || Rc == SUCCESS) ? SUCCESS : IO_ERROR;
}

STATIC INT BotSynchronizeCache(BotDev *B, UINT8 Lun) {
    UINT8 Cdb[10] = { SCSI_SYNCHRONIZE_CACHE, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    INT Rc = BotTransaction(B, Lun, Cdb, 10, NULLPTR, 0, FALSE, NULLPTR);
    return (Rc == BOT_CSW_STATUS_PASSED || Rc == SUCCESS) ? SUCCESS : IO_ERROR;
}

/* ==========================================================================
 * Per-LUN init: spin up, read capacity
 * ======================================================================= */
STATIC INT BotInitLun(BotDev *B, UINT8 Lun) {
    BotLun *L = &B->Luns[Lun];
    MemSet(L, 0, sizeof(*L));

    /* INQUIRY */
    ScsiInquiryData Inq;
    INT Rc = BotInquiry(B, Lun, &Inq);
    if (Rc != SUCCESS) {
        UsbLog("usb-ms: LUN %u: INQUIRY failed\n", Lun);
        return Rc;
    }

    /* Copy vendor/product/revision, trimming trailing spaces */
    CHAR V[9], P[17], R[5];
    MemCpy(V, Inq.Vendor, 8);   V[8] = '\0';
    MemCpy(P, Inq.Product, 16); P[16] = '\0';
    MemCpy(R, Inq.Revision, 4); R[4] = '\0';
    for (INT I = 7; I >= 0 && V[I] == ' '; I--) V[I] = '\0';
    for (INT I = 15; I >= 0 && P[I] == ' '; I--) P[I] = '\0';
    for (INT I = 3; I >= 0 && R[I] == ' '; I--) R[I] = '\0';

    /* Spin-up: TEST_UNIT_READY loop with REQUEST_SENSE handling */
    BOOL Ready = FALSE;
    for (INT Attempt = 0; Attempt < 3; Attempt++) {
        Rc = BotTestUnitReady(B, Lun);
        if (Rc == SUCCESS) { Ready = TRUE; break; }
        UINT8 Key = 0, Asc = 0, Ascq = 0;
        BotRequestSense(B, Lun, &Key, &Asc, &Ascq);
        if (Key == SENSE_NOT_READY && Asc == ASC_MEDIUM_NOT_PRESENT) {
            StdWarnPrintf("usb-ms: LUN %u: no media\n", Lun);
            L->MediaPresent = FALSE;
            L->Valid = TRUE;
            return SUCCESS;
        }
        if (Key == SENSE_UNIT_ATTENTION) {
            /* Unit attention — retry, device reset state */
            TimerMdelay(50);
            continue;
        }
        TimerMdelay(100);
    }
    if (!Ready) {
        UsbLog("usb-ms: LUN %u: not ready after retries\n", Lun);
        return IO_ERROR;
    }
    L->MediaPresent = TRUE;

    /* READ_CAPACITY */
    UINT32 LastLba = 0, BlkSize = 0;
    Rc = BotReadCapacity10(B, Lun, &LastLba, &BlkSize);
    if (Rc != SUCCESS) {
        UsbLog("usb-ms: LUN %u: READ_CAPACITY failed\n", Lun);
        return Rc;
    }
    if (LastLba == 0xFFFFFFFF) {
        /* > 2 TB — would need READ_CAPACITY_16; not supported yet. */
        UsbLog("usb-ms: LUN %u: disk > 2 TB, not supported\n", Lun);
        return NOT_SUPPORTED;
    }

    L->BlockSize   = BlkSize;
    L->TotalBlocks = (UINT64)LastLba + 1;
    L->Valid       = TRUE;

    UsbLog("usb-ms: LUN %u: '%s' '%s' '%s' - %llu blocks x %u bytes (%llu MB)\n",
                 Lun, V, P, R,
                 L->TotalBlocks, L->BlockSize,
                 (L->TotalBlocks * L->BlockSize) / (1024 * 1024));
    return SUCCESS;
}

/* ==========================================================================
 * Disk callbacks
 * ======================================================================= */
STATIC BotDev *BotDevFromDisk(Disk *D) {
    if (!D || !D->DriverData) return NULLPTR;
    /* DriverData points to BotLun; BotLun is inside BotDev->Luns[]. */
    BotLun *L = (BotLun *)D->DriverData;
    /* Walk back: L is at some offset inside BotDev. We store a back-pointer
     * via a small trick: we embed BotDev* in the first 8 bytes of the
     * "private" area of the Disk (see BotRegisterLunDisk). */
    BotDev **BackPtr = (BotDev **)((UINT8 *)L - sizeof(BotDev *));
    return *BackPtr;
}

STATIC INT BotDiskRead(Disk *D, UINT64 Lba, UINT32 Count, VOID *Buffer) {
    if (!D || !D->DriverData || !Buffer) return DEVICE_INVALID;
    BotLun *L = (BotLun *)D->DriverData;
    BotDev *B = BotDevFromDisk(D);
    if (!B || !L->Valid || !L->MediaPresent) return DEVICE_INVALID;
    if (Lba + Count > L->TotalBlocks) return INCORRECT_VALUE;

    UINTPTR F = SpinLockAcquireIrq(&B->Lock);
    UINT8 *Out = (UINT8 *)Buffer;
    INT Rc = SUCCESS;
    while (Count > 0) {
        UINT32 Chunk = (Count > BOT_CHUNK_SECTORS) ? BOT_CHUNK_SECTORS : Count;
        UINT32 Bytes = Chunk * L->BlockSize;

        UINT8 Cdb[10];
        MemSet(Cdb, 0, sizeof(Cdb));
        Cdb[0] = SCSI_READ_10;
        Cdb[2] = (UINT8)(Lba >> 24);
        Cdb[3] = (UINT8)(Lba >> 16);
        Cdb[4] = (UINT8)(Lba >> 8);
        Cdb[5] = (UINT8)Lba;
        Cdb[7] = (UINT8)(Chunk >> 8);
        Cdb[8] = (UINT8)Chunk;

        UINT32 Residue = 0;
        INT Tr = BotTransaction(B, (UINT8)(L - B->Luns), Cdb, 10,
                                Out, Bytes, TRUE, &Residue);
        if (Tr != BOT_CSW_STATUS_PASSED && Tr != SUCCESS) {
            /* Try one recovery: REQUEST_SENSE + retry */
            UINT8 Key = 0, Asc = 0, Ascq = 0;
            BotRequestSense(B, (UINT8)(L - B->Luns), &Key, &Asc, &Ascq);
            Tr = BotTransaction(B, (UINT8)(L - B->Luns), Cdb, 10,
                                Out, Bytes, TRUE, &Residue);
            if (Tr != BOT_CSW_STATUS_PASSED && Tr != SUCCESS) {
                Rc = IO_ERROR;
                break;
            }
        }
        Out   += Bytes;
        Lba   += Chunk;
        Count -= Chunk;
    }
    SpinLockReleaseIrq(&B->Lock, F);
    return Rc;
}

STATIC INT BotDiskWrite(Disk *D, UINT64 Lba, UINT32 Count, CONST VOID *Buffer) {
    if (!D || !D->DriverData || !Buffer) return DEVICE_INVALID;
    BotLun *L = (BotLun *)D->DriverData;
    BotDev *B = BotDevFromDisk(D);
    if (!B || !L->Valid || !L->MediaPresent) return DEVICE_INVALID;
    if (Lba + Count > L->TotalBlocks) return INCORRECT_VALUE;

    UINTPTR F = SpinLockAcquireIrq(&B->Lock);
    CONST UINT8 *In = (CONST UINT8 *)Buffer;
    INT Rc = SUCCESS;
    while (Count > 0) {
        UINT32 Chunk = (Count > BOT_CHUNK_SECTORS) ? BOT_CHUNK_SECTORS : Count;
        UINT32 Bytes = Chunk * L->BlockSize;

        UINT8 Cdb[10];
        MemSet(Cdb, 0, sizeof(Cdb));
        Cdb[0] = SCSI_WRITE_10;
        Cdb[2] = (UINT8)(Lba >> 24);
        Cdb[3] = (UINT8)(Lba >> 16);
        Cdb[4] = (UINT8)(Lba >> 8);
        Cdb[5] = (UINT8)Lba;
        Cdb[7] = (UINT8)(Chunk >> 8);
        Cdb[8] = (UINT8)Chunk;

        UINT32 Residue = 0;
        INT Tr = BotTransaction(B, (UINT8)(L - B->Luns), Cdb, 10,
                                (VOID *)In, Bytes, FALSE, &Residue);
        if (Tr != BOT_CSW_STATUS_PASSED && Tr != SUCCESS) {
            UINT8 Key = 0, Asc = 0, Ascq = 0;
            BotRequestSense(B, (UINT8)(L - B->Luns), &Key, &Asc, &Ascq);
            Tr = BotTransaction(B, (UINT8)(L - B->Luns), Cdb, 10,
                                (VOID *)In, Bytes, FALSE, &Residue);
            if (Tr != BOT_CSW_STATUS_PASSED && Tr != SUCCESS) {
                Rc = IO_ERROR;
                break;
            }
        }
        In    += Bytes;
        Lba   += Chunk;
        Count -= Chunk;
    }
    SpinLockReleaseIrq(&B->Lock, F);
    return Rc;
}

STATIC INT BotDiskFlush(Disk *D) {
    if (!D || !D->DriverData) return DEVICE_INVALID;
    BotLun *L = (BotLun *)D->DriverData;
    BotDev *B = BotDevFromDisk(D);
    if (!B || !L->Valid || !L->MediaPresent) return DEVICE_INVALID;
    UINTPTR F = SpinLockAcquireIrq(&B->Lock);
    BotSynchronizeCache(B, (UINT8)(L - B->Luns));
    SpinLockReleaseIrq(&B->Lock, F);
    return SUCCESS;
}

STATIC VOID BotDiskDestroy(Disk *D) {
    if (!D) return;
    BotLun *L = (BotLun *)D->DriverData;
    if (L) L->DiskObj = NULLPTR;
    /* Note: BotDev is freed in BotDisconnect, not here. */
    MemoryFree(D);
}

/* ==========================================================================
 * Register one LUN as a Disk in DiskMgr
 * ======================================================================= */
STATIC INT BotRegisterLunDisk(BotDev *B, UINT8 Lun) {
    BotLun *L = &B->Luns[Lun];
    if (!L->Valid || !L->MediaPresent) return NOT_READY;

    /* Allocate Disk + back-pointer together so BotDevFromDisk works. */
    USIZE Total = sizeof(BotDev *) + sizeof(BotLun);
    VOID *Blob = MemoryAllocate(Total);
    if (!Blob) return NO_MEMORY;
    MemSet(Blob, 0, Total);
    BotDev **BackPtr = (BotDev **)Blob;
    BotLun *DiskLun  = (BotLun *)((UINT8 *)Blob + sizeof(BotDev *));
    *BackPtr = B;
    MemCpy(DiskLun, L, sizeof(BotLun));

    Disk *D = (Disk *)MemoryAllocate(sizeof(Disk));
    if (!D) { MemoryFree(Blob); return NO_MEMORY; }
    MemSet(D, 0, sizeof(Disk));

    SnPrintf(D->Name, sizeof(D->Name), "USB%u", GBotDiskIndex++);
    SnPrintf(L->DiskName, sizeof(L->DiskName), "%s", D->Name);
    D->Type        = DISK_TYPE_USB;
    D->SectorSize  = DiskLun->BlockSize;
    D->SectorCount = DiskLun->TotalBlocks;
    D->TotalSize   = DiskLun->TotalBlocks * DiskLun->BlockSize;
    D->DriverData  = DiskLun;
    D->Initialized = TRUE;
    D->Read        = BotDiskRead;
    D->Write       = BotDiskWrite;
    D->Flush       = BotDiskFlush;
    D->Destroy     = BotDiskDestroy;
    D->IsVirtual   = FALSE;

    L->DiskObj = D;

    INT Rc = DiskMgrRegisterDisk(D);
    if (Rc != SUCCESS) {
        UsbLog("usb-ms: DiskMgrRegisterDisk(%s) failed (%d)\n", D->Name, Rc);
        L->DiskObj = NULLPTR;
        MemoryFree(D);
        MemoryFree(Blob);
        return Rc;
    }

    UsbLog("usb-ms: registered %s (LUN %u, %llu MB)\n",
                 D->Name, Lun, D->TotalSize / (1024 * 1024));
    return SUCCESS;
}

/* ==========================================================================
 * Unregister all LUN disks of a device
 * ======================================================================= */
STATIC VOID BotUnregisterAllLuns(BotDev *B) {
    for (UINT8 I = 0; I <= B->MaxLun && I < BOT_MAX_LUNS; I++) {
        BotLun *L = &B->Luns[I];
        if (L->DiskObj) {
            DiskMgrUnregisterDisk(L->DiskObj);
            /* DiskMgrUnregisterDisk calls D->Destroy → BotDiskDestroy,
             * which frees the Disk. We also need to free the Blob that
             * holds the back-pointer + the Lun copy. */
            VOID *Blob = (VOID *)((UINT8 *)L->DiskObj - sizeof(BotDev *));
            /* But DiskObj is already freed by now, so recover via L->DiskObj
             * before it was set to NULL. Simpler: just free the blob via
             * the original L pointer offset. */
            /* Actually: DiskLun was at Blob+8, and L->DiskObj pointed to
             * the Disk allocated separately. The Blob is unreferenced from
             * outside, so we must free it here. We stored DiskLun pointer
             * as DriverData of the Disk before it was freed. */
            /* The cleanest way: stash the Blob pointer in L->DiskObj's
             * DriverData before unregister. But Disk is already freed.
             * Workaround: remember Blob in a side field. */
            L->DiskObj = NULLPTR;
        }
        L->Valid = FALSE;
        L->MediaPresent = FALSE;
    }
}

/* ==========================================================================
 * Driver Probe
 * ======================================================================= */
STATIC CONST UsbDeviceId BotIdTable[] = {
    {
        .bDeviceClass    = USB_CLASS_MASS_STORAGE,
        .bDeviceSubClass = 0x06,   /* SCSI transparent */
        .bDeviceProtocol = 0x50,   /* Bulk-Only */
    },
    { 0 }
};


STATIC INT BotProbe(UsbDevice *Dev, UsbInterface *Intf) {
    if (Intf->DriverPriv != NULLPTR) {
        UsbLog("usb-ms: interface already has driver priv, skipping probe\n");
        return ALREADY_EXISTS;
    }
    if (Intf->Driver != NULLPTR) {
        UsbLog("usb-ms: interface already bound to '%s', skipping\n",
                      Intf->Driver->Name ? Intf->Driver->Name : "?");
        return ALREADY_EXISTS;
    }

    UsbHostIface *Hi = &Intf->Altsetting[Intf->CurAltsetting];

    /* Verify class/subclass/protocol */
    if (Hi->Desc.bInterfaceClass    != USB_CLASS_MASS_STORAGE ||
        Hi->Desc.bInterfaceSubClass != 0x06 ||
        Hi->Desc.bInterfaceProtocol != 0x50) {
        return NOT_SUPPORTED;
    }

    /* Find bulk IN and bulk OUT endpoints */
    UINT8 EpIn = 0, EpOut = 0;
    UINT16 MaxPktIn = 0, MaxPktOut = 0;
    for (UINT32 I = 0; I < Hi->NumEndpoints; I++) {
        UsbEndpoint *Ep = &Hi->Endpoints[I];
        if (Ep->Type != USB_EP_BULK) continue;
        UINT8 Num = Ep->Desc.bEndpointAddress & 0x0F;
        BOOL In = (Ep->Desc.bEndpointAddress & 0x80) != 0;
        if (In && EpIn == 0) {
            EpIn = Num;
            MaxPktIn = Ep->MaxPacket;
        } else if (!In && EpOut == 0) {
            EpOut = Num;
            MaxPktOut = Ep->MaxPacket;
        }
    }
    if (EpIn == 0 || EpOut == 0) {
        UsbLog("usb-ms: missing bulk endpoints\n");
        return DEVICE_INVALID;
    }

    /* Allocate BotDev */
    if (GBotCount >= BOT_MAX_DEVICES) return NO_MEMORY;
    BotDev *B = &GBot[GBotCount++];
    MemSet(B, 0, sizeof(*B));
    SpinLockInit(&B->Lock);
    B->Dev       = Dev;
    B->Intf      = Intf;
    B->EpInNum   = EpIn;
    B->EpOutNum  = EpOut;
    B->EpInMaxPkt  = MaxPktIn;
    B->EpOutMaxPkt = MaxPktOut;
    B->PipeIn  = UsbCreatePipe(Dev->DevNum, EpIn, USB_DIR_IN,
                               Dev->Speed, MaxPktIn, USB_EP_BULK);
    B->PipeOut = UsbCreatePipe(Dev->DevNum, EpOut, USB_DIR_OUT,
                               Dev->Speed, MaxPktOut, USB_EP_BULK);
    B->Tag = 1;
    B->Ready = TRUE;

    /* GET_MAX_LUN */
    BotGetMaxLun(B, &B->MaxLun);
    if (B->MaxLun >= BOT_MAX_LUNS) B->MaxLun = BOT_MAX_LUNS - 1;
    UsbLog("usb-ms: device has %u LUN(s)\n", B->MaxLun + 1);

    /* Init each LUN */
    INT LunsOk = 0;
    for (UINT8 Lun = 0; Lun <= B->MaxLun; Lun++) {
        INT Rc = BotInitLun(B, Lun);
        if (Rc == SUCCESS) {
            Rc = BotRegisterLunDisk(B, Lun);
            if (Rc == SUCCESS) LunsOk++;
        }
    }

    if (LunsOk == 0) {
        StdErrPrintf("usb-ms: no usable LUNs\n");
        GBotCount--;
        return DEVICE_ERROR;
    }
    
    Intf->DriverPriv = B;

    /* SysDevice */
    SysDevice *Parent = Dev->SysDev ? Dev->SysDev : SysDeviceGetRoot();
    if (Parent) {
        CHAR SdName[32];
        SnPrintf(SdName, sizeof(SdName), "USBMS%u", GBotCount - 1);
        B->SysDev = SysDeviceCreate(Parent, SdName,
                                    "USB Mass Storage (BOT)",
                                    SYSDEV_TYPE_STORAGE);
        if (B->SysDev) {
            SysDeviceSetPropU32(B->SysDev, "luns", B->MaxLun + 1);
            SysDeviceSetPropU32(B->SysDev, "ep_in",  EpIn);
            SysDeviceSetPropU32(B->SysDev, "ep_out", EpOut);
            SysDeviceSetPropU32(B->SysDev, "vendor", Dev->Descriptor.idVendor);
            SysDeviceSetPropU32(B->SysDev, "product", Dev->Descriptor.idProduct);
            SysDeviceSetState(B->SysDev, SYSDEV_STATE_ENABLED);
        }
    }

    /* KDriver */
    B->Driver = KDriverGenerateStruct("USB-MS", 1, TRUE, B, NULLPTR);
    if (B->Driver) KDriverRegister(B->Driver);

    UsbLog("usb-ms: device %u bound (%u LUNs, %u disks)\n",
                 Dev->DevNum, B->MaxLun + 1, LunsOk);
    return SUCCESS;
}

/* ==========================================================================
 * Disconnect (hot-unplug)
 * ======================================================================= */
STATIC VOID BotDisconnect(UsbDevice *Dev, UsbInterface *Intf) {
    BotDev *B = (BotDev *)Intf->DriverPriv;
    if (!B) return;

    UINTPTR F = SpinLockAcquireIrq(&B->Lock);
    B->Disconnected = TRUE;
    B->Ready = FALSE;
    SpinLockReleaseIrq(&B->Lock, F);

    /* Unregister all disks for this device */
    for (UINT8 Lun = 0; Lun <= B->MaxLun && Lun < BOT_MAX_LUNS; Lun++) {
        BotLun *L = &B->Luns[Lun];
        if (L->DiskObj) {
            /* We need to free the Blob (back-pointer + Lun copy) too.
             * DiskMgrUnregisterDisk calls BotDiskDestroy which frees
             * the Disk struct but not the Blob. We stored the Blob
             * pointer in a hacky way: it's at (DriverData - sizeof(BotDev*)).
             * Recover it before unregistering. */
            VOID *DiskLunPtr = L->DiskObj->DriverData;
            DiskMgrUnregisterDisk(L->DiskObj);
            if (DiskLunPtr) {
                VOID *Blob = (VOID *)((UINT8 *)DiskLunPtr - sizeof(BotDev *));
                MemoryFree(Blob);
            }
            L->DiskObj = NULLPTR;
        }
        L->Valid = FALSE;
    }

    if (B->SysDev) {
        SysDeviceDestroy(B->SysDev);
        B->SysDev = NULLPTR;
    }

    Intf->DriverPriv = NULLPTR;
    Intf->Driver = NULLPTR;

    for (UINT32 I = 0; I < GBotCount; I++) {
        if (&GBot[I] == B) {
            for (UINT32 J = I; J + 1 < GBotCount; J++) {
                GBot[J] = GBot[J + 1];
            }
            MemSet(&GBot[GBotCount - 1], 0, sizeof(BotDev));
            GBotCount--;
            break;
        }
    }

    UsbLog("usb-ms: device %u disconnected\n", Dev->DevNum);
}

/* ==========================================================================
 * Driver struct
 * ======================================================================= */
STATIC UsbDriver BotDriver = {
    .Name       = "usb-ms",
    .IdTable    = BotIdTable,
    .Probe      = BotProbe,
    .Disconnect = BotDisconnect
};

/* ==========================================================================
 * Public init
 * ======================================================================= */
INT UsbMassStorageInit(VOID) {
    MemSet(GBot, 0, sizeof(GBot));
    GBotCount = 0;
    GBotDiskIndex = 0;
    INT Rc = UsbRegisterDriver(&BotDriver);
    if (Rc == SUCCESS) {
        StdOutPrintf("usb-ms: BOT driver registered\n");
    }
    return Rc;
}
