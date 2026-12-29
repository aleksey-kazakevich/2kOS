#pragma once

#include <Types.h>

/* ==========================================================================
 * xHCI 1.2 register / TRB definitions
 * ======================================================================= */

/* Capability registers (offset from BAR0) */
#define XHCI_CAPLENGTH      0x00   /* 8-bit */
#define XHCI_HCVERSION      0x02   /* 16-bit */
#define XHCI_HCSPARAMS1     0x04
#define XHCI_HCSPARAMS2     0x08
#define XHCI_HCSPARAMS3     0x0C
#define XHCI_HCCPARAMS1     0x10
#define XHCI_DBOFF          0x14
#define XHCI_RTSOFF         0x18

#define XHCI_HCS1_MAXSLOTS(x)   ((x) & 0xFF)
#define XHCI_HCS1_MAXINTRS(x)   (((x) >> 8) & 0x7FF)
#define XHCI_HCS1_MAXPORTS(x)   (((x) >> 24) & 0xFF)

#define XHCI_HCS2_IST(x)        ((x) & 0xF)
#define XHCI_HCS2_ERSTMAX(x)    (((x) >> 4) & 0xF)
#define XHCI_HCS2_SCRATCH_LO(x) (((x) >> 21) & 0x1F)
#define XHCI_HCS2_SPR(x)        (((x) >> 26) & 1)
#define XHCI_HCS2_SCRATCH_HI(x) (((x) >> 27) & 0x1F)

#define XHCI_HCC1_AC64          (1u << 0)
#define XHCI_HCC1_BNC           (1u << 1)
#define XHCI_HCC1_CSZ           (1u << 2)   /* 64-byte contexts */
#define XHCI_HCC1_PPC           (1u << 3)   /* port power control */
#define XHCI_HCC1_PIND          (1u << 4)
#define XHCI_HCC1_LHRC          (1u << 5)
#define XHCI_HCC1_LTC           (1u << 6)
#define XHCI_HCC1_NSS           (1u << 7)
#define XHCI_HCC1_XECP(x)       (((x) >> 16) << 2)

/* Extended capability IDs */
#define XHCI_EXT_CAP_LEGACY     1
#define XHCI_EXT_CAP_SUPPORTED_PROTOCOL 2

/* USBCMD */
#define XHCI_CMD_RS             (1u << 0)
#define XHCI_CMD_HCRST          (1u << 1)
#define XHCI_CMD_INTE           (1u << 2)
#define XHCI_CMD_HSEE           (1u << 3)
#define XHCI_CMD_LHCRST         (1u << 4)
#define XHCI_CMD_EWE            (1u << 7)

/* USBSTS */
#define XHCI_STS_HCH            (1u << 0)
#define XHCI_STS_HSE            (1u << 2)
#define XHCI_STS_EINT           (1u << 3)
#define XHCI_STS_PCD            (1u << 4)
#define XHCI_STS_SSS            (1u << 8)
#define XHCI_STS_RSS            (1u << 9)
#define XHCI_STS_SRE            (1u << 10)
#define XHCI_STS_CNR            (1u << 11)
#define XHCI_STS_HCE            (1u << 12)

/* Operational registers (offset from Op base) */
#define XHCI_OP_USBCMD      0x00
#define XHCI_OP_USBSTS      0x04
#define XHCI_OP_PAGESIZE    0x08
#define XHCI_OP_DNCTRL      0x14
#define XHCI_OP_CRCR        0x18   /* 64-bit */
#define XHCI_OP_DCBAAP      0x30   /* 64-bit */
#define XHCI_OP_CONFIG      0x38
#define XHCI_OP_PORTSC_BASE 0x400
#define XHCI_PORTSC(n)      (XHCI_OP_PORTSC_BASE + 0x10 * ((n) - 1))

/* CRCR bits */
#define XHCI_CRCR_RCS       (1u << 0)

/* PORTSC */
#define XHCI_PORT_CCS       (1u << 0)
#define XHCI_PORT_PED       (1u << 1)
#define XHCI_PORT_OCA       (1u << 3)
#define XHCI_PORT_PR        (1u << 4)
#define XHCI_PORT_PLS_MASK  (0xFu << 5)
#define XHCI_PORT_PP        (1u << 9)
#define XHCI_PORT_SPEED_MASK (0xFu << 10)
#define XHCI_PORT_SPEED_SHIFT 10
#define XHCI_PORT_PIC_MASK  (0x3u << 14)
#define XHCI_PORT_LWS       (1u << 16)
#define XHCI_PORT_CSC       (1u << 17)
#define XHCI_PORT_PEC       (1u << 18)
#define XHCI_PORT_WRC       (1u << 19)
#define XHCI_PORT_OCC       (1u << 20)
#define XHCI_PORT_PRC       (1u << 21)
#define XHCI_PORT_PLC       (1u << 22)
#define XHCI_PORT_CEC       (1u << 23)
#define XHCI_PORT_CAS       (1u << 24)
#define XHCI_PORT_WCE       (1u << 25)
#define XHCI_PORT_WDE       (1u << 26)
#define XHCI_PORT_WOE       (1u << 27)
#define XHCI_PORT_DR        (1u << 30)
#define XHCI_PORT_WPR       (1u << 31)

#define XHCI_PORT_CHANGE_BITS \
    (XHCI_PORT_CSC | XHCI_PORT_PEC | XHCI_PORT_WRC | XHCI_PORT_OCC | \
     XHCI_PORT_PRC | XHCI_PORT_PLC | XHCI_PORT_CEC | XHCI_PORT_WPR)

/* Port speed (PSI) */
#define XHCI_PS_FULL        1
#define XHCI_PS_LOW         2
#define XHCI_PS_HIGH        3
#define XHCI_PS_SUPER       4
#define XHCI_PS_SUPER_PLUS  5

/* Runtime registers (offset from Rt base) */
#define XHCI_RT_MFINDEX     0x00
#define XHCI_RT_IR_BASE     0x20
#define XHCI_RT_IR_STRIDE   0x20
#define XHCI_IR_IMAN        0x00
#define XHCI_IR_IMOD        0x04
#define XHCI_IR_ERSTSZ      0x08
#define XHCI_IR_ERSTBA      0x10   /* 64-bit */
#define XHCI_IR_ERDP        0x18   /* 64-bit */

#define XHCI_IMAN_IP        (1u << 0)   /* W1C */
#define XHCI_IMAN_IE        (1u << 1)
#define XHCI_ERDP_EHB       (1ULL << 3) /* W1C */

/* ==========================================================================
 * TRBs
 * ======================================================================= */
#define XHCI_TRB_NORMAL         1
#define XHCI_TRB_SETUP_STAGE    2
#define XHCI_TRB_DATA_STAGE     3
#define XHCI_TRB_STATUS_STAGE   4
#define XHCI_TRB_ISOCH          5
#define XHCI_TRB_LINK           6
#define XHCI_TRB_EVENT_DATA     7
#define XHCI_TRB_NOOP           8
#define XHCI_TRB_ENABLE_SLOT    9
#define XHCI_TRB_DISABLE_SLOT   10
#define XHCI_TRB_ADDRESS_DEVICE 11
#define XHCI_TRB_CONFIGURE_EP   12
#define XHCI_TRB_EVALUATE_CTX   13
#define XHCI_TRB_RESET_EP       14
#define XHCI_TRB_STOP_EP        15
#define XHCI_TRB_SET_TR_DEQ     16
#define XHCI_TRB_RESET_DEVICE   17
#define XHCI_TRB_NOOP_CMD       23

#define XHCI_TRB_TRANSFER_EVENT     32
#define XHCI_TRB_CMD_COMPLETION     33
#define XHCI_TRB_PORT_STATUS_CHANGE 34
#define XHCI_TRB_HOST_CONTROLLER    37
#define XHCI_TRB_MFINDEX_WRAP       39

#define XHCI_TRB_CYCLE      (1u << 0)
#define XHCI_TRB_TC         (1u << 1)   /* toggle cycle (LINK) */
#define XHCI_TRB_ISP        (1u << 2)
#define XHCI_TRB_NS         (1u << 3)
#define XHCI_TRB_CHAIN      (1u << 4)
#define XHCI_TRB_IOC        (1u << 5)
#define XHCI_TRB_IDT        (1u << 6)
#define XHCI_TRB_BEI_MASK   (0xFu << 6)
#define XHCI_TRB_TYPE(x)    (((UINT32)(x)) << 10)
#define XHCI_TRB_DIR        (1u << 16)  /* data/status stage: 1 = IN */
#define XHCI_TRB_TRT_MASK   (3u << 16)  /* setup stage transfer type */
#define XHCI_TRB_TRT_NO     (0u << 16)
#define XHCI_TRB_TRT_OUT    (2u << 16)
#define XHCI_TRB_TRT_IN     (3u << 16)
#define XHCI_TRB_BSR        (1u << 9)   /* address device: block set address */
#define XHCI_TRB_DC         (1u << 9)   /* configure ep: deconfigure */
#define XHCI_TRB_SLOT(x)    (((UINT32)(x)) << 24)
#define XHCI_TRB_EP(x)      (((UINT32)(x)) << 16)
#define XHCI_TRB_SLOT_TYPE(x) (((UINT32)(x)) << 16)

/* Completion codes */
#define XHCI_CC_SUCCESS             1
#define XHCI_CC_DATA_BUFFER_ERROR   2
#define XHCI_CC_BABBLE              3
#define XHCI_CC_USB_TRANSACTION     4
#define XHCI_CC_TRB_ERROR           5
#define XHCI_CC_STALL               6
#define XHCI_CC_RESOURCE_ERROR      7
#define XHCI_CC_BANDWIDTH_ERROR     8
#define XHCI_CC_NO_SLOTS            9
#define XHCI_CC_INVALID_STREAM      10
#define XHCI_CC_SLOT_NOT_ENABLED    11
#define XHCI_CC_EP_NOT_ENABLED      12
#define XHCI_CC_SHORT_PACKET        13
#define XHCI_CC_RING_UNDERRUN       14
#define XHCI_CC_RING_OVERRUN        15
#define XHCI_CC_EVENT_RING_FULL     16
#define XHCI_CC_PARAMETER_ERROR     17
#define XHCI_CC_BANDWIDTH_OVERRUN   18
#define XHCI_CC_CONTEXT_STATE       19
#define XHCI_CC_NO_PING_RESPONSE    20
#define XHCI_CC_EVENT_RING_FULL2    21
#define XHCI_CC_INCOMPATIBLE_DEVICE 22
#define XHCI_CC_MISSED_SERVICE      23
#define XHCI_CC_CMD_RING_STOPPED    24
#define XHCI_CC_CMD_ABORTED         25
#define XHCI_CC_STOPPED             26
#define XHCI_CC_STOPPED_LENGTH      27

/* ==========================================================================
 * Contexts (accessed as UINT32 dwords; stride = 32 or 64)
 * ======================================================================= */
/* Slot context */
#define XHCI_SLOT_D0_ROUTE(x)    ((x) & 0xFFFFF)
#define XHCI_SLOT_D0_SPEED(x)    (((UINT32)(x)) << 20)
#define XHCI_SLOT_D0_MTT         (1u << 25)
#define XHCI_SLOT_D0_HUB         (1u << 26)
#define XHCI_SLOT_D0_ENTRIES(x)  (((UINT32)(x)) << 27)
#define XHCI_SLOT_D1_ROOTPORT(x) (((UINT32)(x)) << 16)
#define XHCI_SLOT_D1_NUMPORTS(x) (((UINT32)(x)) << 24)
#define XHCI_SLOT_D2_PARENTHUB(x) ((UINT32)(x) & 0xFF)
#define XHCI_SLOT_D2_PARENTPORT(x) (((UINT32)(x)) << 8)
#define XHCI_SLOT_D2_TT(x)       (((UINT32)(x)) << 16)
#define XHCI_SLOT_D2_INTR(x)     (((UINT32)(x)) << 22)
#define XHCI_SLOT_D3_ADDR(x)     ((UINT32)(x) & 0xFF)
#define XHCI_SLOT_D3_STATE(x)    (((UINT32)(x)) << 27)

/* Endpoint context */
#define XHCI_EP_D0_INTERVAL(x)   (((UINT32)(x)) << 16)
#define XHCI_EP_D0_CERR(x)       (((UINT32)(x)) << 1)
#define XHCI_EP_D0_TYPE(x)       (((UINT32)(x)) << 3)
#define XHCI_EP_D0_MAXBURST(x)   (((UINT32)(x)) << 8)
#define XHCI_EP_D0_MPS(x)        (((UINT32)(x)) << 16)
#define XHCI_EP_D2_DCS           (1ULL << 0)
#define XHCI_EP_D3_AVGTRB(x)     ((UINT32)(x) & 0xFFFF)

#define XHCI_EP_TYPE_ISO_OUT    1
#define XHCI_EP_TYPE_BULK_OUT   2
#define XHCI_EP_TYPE_INT_OUT    3
#define XHCI_EP_TYPE_CONTROL    4
#define XHCI_EP_TYPE_ISO_IN     5
#define XHCI_EP_TYPE_BULK_IN    6
#define XHCI_EP_TYPE_INT_IN     7

/* Input control context: dword0 = drop flags, dword1 = add flags.
 * Bit 0 = slot, bit N = endpoint DCI N. */
#define XHCI_ICC_ADD_SLOT   (1u << 0)
#define XHCI_ICC_ADD_EP0    (1u << 1)
#define XHCI_ICC_ADD_DCI(n) (1u << (n))

typedef struct ATTRIBUTE(packed) {
    UINT64 Parameter;
    UINT32 Status;
    UINT32 Control;
} XhciTrb;

typedef struct ATTRIBUTE(packed) {
    UINT64 RingSegmentBase;
    UINT32 RingSegmentSize;
    UINT32 Reserved;
} XhciErstEntry;
