#pragma once
#include <Usb/Usb.h>
#include <Types.h>

/* ==========================================================================
 * UHCI spec (USB 1.1, Intel)
 * ======================================================================= */
#define UHCI_CLASS_SERIAL       0x0C
#define UHCI_SUBCLASS_USB       0x03
#define UHCI_PROGIF_UHCI        0x00

/* I/O register offsets (BAR4) */
#define UHCI_USBCMD             0x00    /* 16-bit: Command */
#define UHCI_USBSTS             0x02    /* 16-bit: Status (W1C) */
#define UHCI_USBINTR            0x04    /* 16-bit: Interrupt Enable */
#define UHCI_FRNUM              0x06    /* 16-bit: Frame Number */
#define UHCI_FRBASEADD          0x08    /* 32-bit: Frame Base Address */
#define UHCI_SOFMOD             0x0C    /*  8-bit: Start of Frame Modify */
#define UHCI_PORTSC1            0x10    /* 16-bit: Port 1 Status/Control */
#define UHCI_PORTSC2            0x12    /* 16-bit: Port 2 Status/Control */

/* USBCMD bits */
#define UHCI_CMD_RS             (1u << 0)   /* Run/Stop */
#define UHCI_CMD_HCRESET        (1u << 1)   /* Host Controller Reset */
#define UHCI_CMD_GRESET         (1u << 2)   /* Global Reset */
#define UHCI_CMD_EGSM           (1u << 3)   /* Global Suspend Mode */
#define UHCI_CMD_FGR            (1u << 4)   /* Force Global Resume */
#define UHCI_CMD_SWDBG          (1u << 5)   /* Software Debug */
#define UHCI_CMD_CF             (1u << 6)   /* Configure Flag */
#define UHCI_CMD_MAXP           (1u << 7)   /* Max packet size (0=64, 1=32) */

/* USBSTS bits (write 1 to clear) */
#define UHCI_STS_USBINT         (1u << 0)   /* USB Interrupt */
#define UHCI_STS_USBERR         (1u << 1)   /* USB Error */
#define UHCI_STS_RD             (1u << 2)   /* Resume Detect */
#define UHCI_STS_HSE            (1u << 3)   /* Host System Error */
#define UHCI_STS_HCPERR         (1u << 4)   /* Host Controller Process Error */
#define UHCI_STS_HCHALTED       (1u << 5)   /* Host Controller Halted */

/* USBINTR bits */
#define UHCI_INTR_IOC           (1u << 0)   /* Interrupt On Complete */
#define UHCI_INTR_SPI           (1u << 1)   /* Short Packet Interrupt */
#define UHCI_INTR_RI            (1u << 2)   /* Resume Interrupt */
#define UHCI_INTR_TIE           (1u << 3)   /* Timeout/CRC Interrupt */

/* PORTSC bits */
#define UHCI_PORTSC_CCS         (1u << 0)   /* Current Connect Status */
#define UHCI_PORTSC_CSC         (1u << 1)   /* Connect Status Change */
#define UHCI_PORTSC_PE          (1u << 2)   /* Port Enable */
#define UHCI_PORTSC_PO          (1u << 3)   /* Port Overcurrent */
#define UHCI_PORTSC_LSDA        (1u << 8)   /* Low Speed Device Attached */
#define UHCI_PORTSC_RESET       (1u << 9)   /* Port Reset (write) */
#define UHCI_PORTSC_SUSPEND     (1u << 12)  /* Suspend */

/* ==========================================================================
 * Transfer Descriptor (TD) — 16 bytes, 16-byte aligned
 *
 * UHCI TD layout (per spec):
 *   DWORD 0: Link pointer (physical address + control bits)
 *   DWORD 1: Status/Control (CC, active, IOC, etc.)
 *   DWORD 2: Token (PID, device address, endpoint, toggle, maxpkt)
 *   DWORD 3: Buffer pointer (physical address)
 * ======================================================================= */
typedef struct UhciTd {
    UINT32 Link;          /* DWORD 0 */
    UINT32 Status;        /* DWORD 1 */
    UINT32 Token;         /* DWORD 2 */
    UINT32 Buffer;        /* DWORD 3 */
    /* Software fields (not seen by HC) */
    struct UhciTd *NextSw;
    Urb            *Urb;
    VOID           *VirtBuf;      /* DMA buffer virtual address */
    UINT32          AllocSize;
    UINT32          BufLen;       /* Length of data in this TD */
    UINT32          XferOffset;   /* Offset in Urb->TransferBuffer */
    UINT8           Dir;          /* UHCI_PID_IN / UHCI_PID_OUT / SETUP */
    BOOL            IsLast;       /* Last TD in the URB */
    BOOL 			InUse;
} ATTRIBUTE(aligned(16)) UhciTd;

/* Link pointer bits (DWORD 0) */
#define UHCI_PTR_TERM       (1u << 0)   /* Terminate */
#define UHCI_PTR_QH         (1u << 1)   /* Points to QH (not TD) */
#define UHCI_PTR_DEPTH      (1u << 2)   /* Depth-first traversal */
#define UHCI_PTR_VF         (1u << 3)   /* Virtual Frame (for ISO) */

/* TD Status bits (DWORD 1) */
#define UHCI_TD_ACTLEN_MASK 0x7FFu      /* Actual length (bits 10-0) */
#define UHCI_TD_IOC         (1u << 24)  /* Interrupt On Complete */
#define UHCI_TD_IOS         (1u << 25)  /* Isochronous Select */
#define UHCI_TD_LS          (1u << 26)  /* Low Speed device */
#define UHCI_TD_TOGGLE      (1u << 19)  /* Data toggle (for DATA TDs) */
#define UHCI_TD_ERRCNT_SHIFT 27         /* Error counter (bits 28-27) */
#define UHCI_TD_SPD         (1u << 29)  /* Short Packet Detect */
#define UHCI_TD_ACTIVE      (1u << 23)  /* TD is active */
#define UHCI_TD_STALLED     (1u << 22)  /* TD is stalled */
#define UHCI_TD_DBUFERR     (1u << 21)  /* Data buffer error */
#define UHCI_TD_BABBLE      (1u << 20)  /* Babble detected */
#define UHCI_TD_NAK         (1u << 19)  /* NAK received */
#define UHCI_TD_CRCTIMEO    (1u << 18)  /* CRC/Timeout error */
#define UHCI_TD_BITSTUFF    (1u << 17)  /* Bit stuffing error */
#define UHCI_TD_CC_MASK     (0xFu << 28) /* Completion code */
#define UHCI_TD_CC_SHIFT    28
#define UHCI_TD_CC_NOERROR  0x0u
#define UHCI_TD_CC_STALL    0x4u
#define UHCI_TD_DBUFERR_CC  0x5u
#define UHCI_TD_BABBLE_CC   0x8u
#define UHCI_TD_NAK_CC      0x9u

/* TD Token bits (DWORD 2) */
#define UHCI_TOKEN_PID_SHIFT    0
#define UHCI_TOKEN_DEVADDR_SHIFT 8
#define UHCI_TOKEN_ENDPT_SHIFT   15
#define UHCI_TOKEN_TOGGLE_SHIFT  19
#define UHCI_TOKEN_MAXPKT_SHIFT  21

/* PID codes */
#define UHCI_PID_OUT        0xE1u
#define UHCI_PID_IN         0x69u
#define UHCI_PID_SETUP      0x2Du

/* ==========================================================================
 * Queue Head (QH) — 8 bytes hardware + software fields
 * ======================================================================= */
typedef struct UhciQh {
    UINT32 Link;          /* DWORD 0: link to next QH */
    UINT32 Element;       /* DWORD 1: link to first TD in queue */
    /* Software fields */
    struct UhciQh *NextQh;
    UhciTd        *FirstTd;
    UhciTd        *LastTd;
    Urb           *Urb;
    BOOL 		   InUse;
} ATTRIBUTE(aligned(16)) UhciQh;

/* ==========================================================================
 * Frame List — 1024 entries, 4KB aligned
 * ======================================================================= */
#define UHCI_FRAMELIST_SIZE     1024
#define UHCI_FRAMELIST_ALIGN    4096

/* ==========================================================================
 * Pools
 * ======================================================================= */
#define UHCI_MAX_QH         128
#define UHCI_MAX_TD         512

/* ==========================================================================
 * HCD state
 * ======================================================================= */
typedef struct UhciHcd {
    UsbHcd      Base;
    UINT16      IoBase;         /* I/O port base (BAR4) */

    /* Frame list */
    UINT32     *FrameListVirt;  /* Virtual address */
    UINT64      FrameListPhys;  /* Physical address */
    UINT16      FrameNumber;    /* Current frame number */

    /* QH/TD pools */
    UhciQh     *QhPool;
    UINT64      QhPoolPhys;
    UINT32      QhUsed;

    UhciTd     *TdPool;
    UINT64      TdPoolPhys;
    UINT32      TdUsed;

    /* Async schedule (control/bulk) — single dummy QH head */
    UhciQh     *AsyncHead;      /* Dummy head QH */

    /* Periodic schedule (interrupt) — one QH per interval */
    UhciQh     *PeriodicQh[32];

    SpinLock    Lock;
    VOLATILE BOOL IrqPending;

    UINT8       EpToggle[128][32];
    BOOL        Initialized;
} UhciHcd;

/* ==========================================================================
 * Public API
 * ======================================================================= */
INT UhciInit(VOID);
