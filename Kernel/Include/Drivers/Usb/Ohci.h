#pragma once

#include <Usb/Usb.h>
#include <Types.h>

/* ==========================================================================
 * OHCI spec rev 1.0
 * ======================================================================= */
#define OHCI_VENDOR_INTEL   0x8086
#define OHCI_VENDOR_VIA     0x1106
#define OHCI_VENDOR_NEC     0x1033
#define OHCI_CLASS_SERIAL   0x0C
#define OHCI_SUBCLASS_USB   0x03
#define OHCI_PROGIF_OHCI    0x10

/* HcControl */
#define OHCI_CTRL_CBSR_MASK  0x03
#define OHCI_CTRL_PLE        (1u << 2)
#define OHCI_CTRL_IE         (1u << 3)
#define OHCI_CTRL_CLE        (1u << 4)
#define OHCI_CTRL_BLE        (1u << 5)
#define OHCI_CTRL_HCFS_MASK  (3u << 6)
#define OHCI_CTRL_HCFS_RESET (0u << 6)
#define OHCI_CTRL_HCFS_RESUME (1u << 6)
#define OHCI_CTRL_HCFS_OPER  (2u << 6)
#define OHCI_CTRL_HCFS_SUSP  (3u << 6)
#define OHCI_CTRL_RWC        (1u << 9)

/* HcCommandStatus */
#define OHCI_CMD_HCR         (1u << 0)
#define OHCI_CMD_CLF         (1u << 1)
#define OHCI_CMD_BLF         (1u << 2)

/* HcInterruptStatus / Enable */
#define OHCI_INT_SO          (1u << 0)
#define OHCI_INT_WDH         (1u << 1)
#define OHCI_INT_SF          (1u << 2)
#define OHCI_INT_RD          (1u << 3)
#define OHCI_INT_UE          (1u << 4)
#define OHCI_INT_FNO         (1u << 5)
#define OHCI_INT_RHSC        (1u << 6)
#define OHCI_INT_MIE         (1u << 31)

/* HcRhPortStatus */
#define OHCI_PORT_CCS        (1u << 0)
#define OHCI_PORT_PES        (1u << 1)
#define OHCI_PORT_PSS        (1u << 2)
#define OHCI_PORT_PRS        (1u << 4)
#define OHCI_PORT_PPS        (1u << 8)
#define OHCI_PORT_LSDA       (1u << 9)
#define OHCI_PORT_CSC        (1u << 16)
#define OHCI_PORT_PESC       (1u << 17)
#define OHCI_PORT_PRSC       (1u << 20)

/* ED Control field bits */
#define OHCI_ED_FA_MASK      0x7F
#define OHCI_ED_EN_MASK      (0xFu << 7)
#define OHCI_ED_EN_SHIFT     7
#define OHCI_ED_DIR_OUT      (1u << 11)
#define OHCI_ED_DIR_IN       (2u << 11)
#define OHCI_ED_SPEED_LOW    (1u << 13)
#define OHCI_ED_SKIP         (1u << 14)
#define OHCI_ED_FORMAT_ISO   (1u << 15)
#define OHCI_ED_MPS_MASK     0x7FF00000u
#define OHCI_ED_MPS_SHIFT    20

/* HeadP bits */
#define OHCI_HEADP_HALTED    (1u << 0)
#define OHCI_HEADP_CARRY     (1u << 1)

/* TD Control field */
#define OHCI_TD_DP_MASK      (3u << 19)
#define OHCI_TD_DP_SETUP     (0u << 19)
#define OHCI_TD_DP_OUT       (1u << 19)
#define OHCI_TD_DP_IN        (2u << 19)
#define OHCI_TD_DI_MASK      (7u << 21)
#define OHCI_TD_DI_NOINT     (7u << 21)
#define OHCI_TD_DI_SET(x)    (((x) & 7) << 21)
#define OHCI_TD_DT_DATA0     (1u << 24)
#define OHCI_TD_DT_DATA1     (OHCI_TD_DT_DATA0 | (1U << 24))
#define OHCI_TD_DT_TOGGLE    (0u << 24)
#define OHCI_TD_EC_MASK      (3u << 26)
#define OHCI_TD_CC_MASK      (0xFu << 28)
#define OHCI_TD_CC_NOERROR   (0x0u << 28)
#define OHCI_TD_CC_STALL     (0x4u << 28)
#define OHCI_TD_CC_GET(td)   ((td) & OHCI_TD_CC_MASK)
#define OHCI_TD_BUFFER_ROUNDING (1U << 18)

/* HCCA */
typedef struct ATTRIBUTE(aligned(256)) {
    UINT32 IntTable[32];
    UINT16 FrameNumber;
    UINT16 Pad1;
    UINT32 DoneHead;
    UINT8  Reserved[116];
} OhciHcca;

/* ED */
typedef struct ATTRIBUTE(aligned(16)) {
    UINT32 Control;
    UINT32 TailP;
    UINT32 HeadP;
    UINT32 NextED;
} OhciEd;

/* TD */
typedef struct OhciTd {
    UINT32 Control;
    UINT32 CurrBufPtr;
    UINT32 NextTD;
    UINT32 BufEnd;
    /* Software fields (not seen by HC) */
    Urb   *Urb;
    struct OhciTd *NextSw;
    VOID  *VirtBuf;       /* Virtual address of this TD's data buffer */
    UINT32 AllocSize;     /* Buffer size — >0 ONLY for the TD that owns the allocation */
    UINT32 BufLen;        /* Length of data buffer for this TD (for ActualLen math) */
    UINT32 XferOffset;    /* Offset in Urb->TransferBuffer where this TD's data goes */
} ATTRIBUTE(aligned(16)) OhciTd;

/* Register offsets */
#define OHCI_REG_REVISION       0x00
#define OHCI_REG_CONTROL        0x04
#define OHCI_REG_CMD_STATUS     0x08
#define OHCI_REG_INT_STATUS     0x0C
#define OHCI_REG_INT_ENABLE     0x10
#define OHCI_REG_INT_DISABLE    0x14
#define OHCI_REG_HCCA           0x18
#define OHCI_REG_PERIOD_CUR     0x1C
#define OHCI_REG_CTRL_HEAD      0x20
#define OHCI_REG_CTRL_CUR       0x24
#define OHCI_REG_BULK_HEAD      0x28
#define OHCI_REG_BULK_CUR       0x2C
#define OHCI_REG_DONE_HEAD      0x30
#define OHCI_REG_FM_INTERVAL    0x34
#define OHCI_REG_FM_REMAINING   0x38
#define OHCI_REG_FM_NUMBER      0x3C
#define OHCI_REG_PERIODIC_START 0x40
#define OHCI_REG_RH_DESC_A      0x48
#define OHCI_REG_RH_DESC_B      0x4C
#define OHCI_REG_RH_STATUS      0x50
#define OHCI_REG_PORT_STATUS(n) (0x54 + 4*(n))

/* HCD private state */
typedef struct OhciHcd {
    UsbHcd      Base;
    VOID       *Mmio;
    UINT64      MmioPhys;
    OhciHcca   *Hcca;
    UINT64      HccaPhys;
    /* ED lists (dummy heads) */
    OhciEd     *ControlHead;
    OhciEd     *BulkHead;
    OhciEd     *PeriodicHead;   // Dummy ED for IntTable
    UINT64      PeriodicHeadPhys;
    /* Pools */
    OhciEd     *EdPool;
    UINT64      EdPoolPhys;
    UINT32      EdUsed;
    OhciTd     *TdPool;
    UINT64      TdPoolPhys;
    UINT32      TdUsed;
    SpinLock    Lock;
    volatile UINT32 FrameNumber;
    BOOL        Initialized;
} OhciHcd;

/* ==========================================================================
 * Public API
 * ======================================================================= */
INT OhciInit(VOID);