#pragma once

#include <SysDevice.h>
#include <SpinLock.h>
#include <Types.h>
#include <List.h>

/* ==========================================================================
 * USB 2.0 / 3.0 spec constants
 * ======================================================================= */
#define USB_MAXCHILDREN         31
#define USB_MAXINTERFACES       32
#define USB_MAXALTSETTING       4
#define USB_MAXENDPOINTS        16
#define USB_MAXCONFIG           8
#define USB_MAXSTRING           128
#define USB_MAXDEVNUM           127

/* Speeds */
#define USB_SPEED_UNKNOWN       0
#define USB_SPEED_LOW           1   /* 1.5 Mbps  */
#define USB_SPEED_FULL          2   /* 12  Mbps  */
#define USB_SPEED_HIGH          3   /* 480 Mbps (EHCI) */
#define USB_SPEED_VARIABLE      4   /* UWB */
#define USB_SPEED_SUPER         5   /* 5 Gbps (XHCI) */
#define USB_SPEED_SUPER_PLUS    6   /* 10 Gbps */

/* Directions */
#define USB_DIR_OUT             0x00
#define USB_DIR_IN              0x80

/* Request types */
#define USB_TYPE_STANDARD       0x00
#define USB_TYPE_CLASS          0x20
#define USB_TYPE_VENDOR         0x40
#define USB_TYPE_RESERVED       0x60

/* Recipients */
#define USB_RECIP_DEVICE        0x00
#define USB_RECIP_INTERFACE     0x01
#define USB_RECIP_ENDPOINT      0x02
#define USB_RECIP_OTHER         0x03

/* Standard requests */
#define USB_REQ_GET_STATUS          0x00
#define USB_REQ_CLEAR_FEATURE       0x01
#define USB_REQ_SET_FEATURE         0x03
#define USB_REQ_SET_ADDRESS         0x05
#define USB_REQ_GET_DESCRIPTOR      0x06
#define USB_REQ_SET_DESCRIPTOR      0x07
#define USB_REQ_GET_CONFIGURATION   0x08
#define USB_REQ_SET_CONFIGURATION   0x09
#define USB_REQ_GET_INTERFACE       0x0A
#define USB_REQ_SET_INTERFACE       0x0B
#define USB_REQ_SYNCH_FRAME         0x0C

/* Descriptor types */
#define USB_DT_DEVICE           0x01
#define USB_DT_CONFIG           0x02
#define USB_DT_STRING           0x03
#define USB_DT_INTERFACE        0x04
#define USB_DT_ENDPOINT         0x05
#define USB_DT_DEVICE_QUALIFIER 0x06
#define USB_DT_OTHER_SPEED      0x07
#define USB_DT_INTERFACE_POWER  0x08
#define USB_DT_OTG              0x09
#define USB_DT_DEBUG            0x0A
#define USB_DT_INTERFACE_ASSOC  0x0B
#define USB_DT_BOS              0x0F
#define USB_DT_HID              0x21
#define USB_DT_HUB              0x29
#define USB_DT_SS_HUB           0x2A

/* Endpoint types */
#define USB_EP_CONTROL          0
#define USB_EP_ISOCHRONOUS      1
#define USB_EP_BULK             2
#define USB_EP_INTERRUPT        3

/* Endpoint transfer attributes (bmAttributes low 2 bits) */
#define USB_EP_ATTR_CTL         0x00
#define USB_EP_ATTR_ISO         0x01
#define USB_EP_ATTR_BULK        0x02
#define USB_EP_ATTR_INT         0x03

/* ISO usage types */
#define USB_ISO_USAGE_ASYNC     0x04
#define USB_ISO_USAGE_ADAPT     0x08
#define USB_ISO_USAGE_SYNC      0x0C

/* Class codes */
#define USB_CLASS_PER_INTERFACE     0x00
#define USB_CLASS_AUDIO             0x01
#define USB_CLASS_COMM              0x02
#define USB_CLASS_HID               0x03
#define USB_CLASS_PHYSICAL          0x05
#define USB_CLASS_STILL_IMAGE       0x06
#define USB_CLASS_PRINTER           0x07
#define USB_CLASS_MASS_STORAGE      0x08
#define USB_CLASS_HUB               0x09
#define USB_CLASS_CDC_DATA          0x0A
#define USB_CLASS_CSCID             0x0B
#define USB_CLASS_CONTENT_SEC       0x0D
#define USB_CLASS_VIDEO             0x0E
#define USB_CLASS_WIRELESS          0xE0
#define USB_CLASS_MISC              0xEF
#define USB_CLASS_APP_SPEC          0xFE
#define USB_CLASS_VENDOR_SPEC       0xFF

/* Feature selectors */
#define USB_DEVICE_REMOTE_WAKEUP    1
#define USB_ENDPOINT_HALT           0
#define USB_TEST_MODE               2

/* Hub port features */
#define USB_PORT_FEAT_CONNECTION    0
#define USB_PORT_FEAT_ENABLE        1
#define USB_PORT_FEAT_SUSPEND       2
#define USB_PORT_FEAT_OVER_CURRENT  3
#define USB_PORT_FEAT_RESET         4
#define USB_PORT_FEAT_POWER         8
#define USB_PORT_FEAT_LOW_SPEED     9
#define USB_PORT_FEAT_C_CONNECTION  16
#define USB_PORT_FEAT_C_ENABLE      17
#define USB_PORT_FEAT_C_SUSPEND     18
#define USB_PORT_FEAT_C_OVER_CURRENT 19
#define USB_PORT_FEAT_C_RESET       20
#define USB_PORT_FEAT_TEST          21
#define USB_PORT_FEAT_INDICATOR     22

/* Hub port status bits */
#define USB_PORT_STAT_CONNECTION    0x0001
#define USB_PORT_STAT_ENABLE        0x0002
#define USB_PORT_STAT_SUSPEND       0x0004
#define USB_PORT_STAT_OVERCURRENT   0x0008
#define USB_PORT_STAT_RESET         0x0010
#define USB_PORT_STAT_POWER         0x0100
#define USB_PORT_STAT_LOW_SPEED     0x0200
#define USB_PORT_STAT_HIGH_SPEED    0x0400
#define USB_PORT_STAT_TEST          0x0800
#define USB_PORT_STAT_INDICATOR     0x1000

/* ==========================================================================
 * On-wire descriptors (packed, little-endian)
 * ======================================================================= */
typedef struct ATTRIBUTE(packed) {
    UINT8  bLength;
    UINT8  bDescriptorType;
    UINT16 bcdUSB;
    UINT8  bDeviceClass;
    UINT8  bDeviceSubClass;
    UINT8  bDeviceProtocol;
    UINT8  bMaxPacketSize0;
    UINT16 idVendor;
    UINT16 idProduct;
    UINT16 bcdDevice;
    UINT8  iManufacturer;
    UINT8  iProduct;
    UINT8  iSerialNumber;
    UINT8  bNumConfigurations;
} UsbDeviceDesc;

typedef struct ATTRIBUTE(packed) {
    UINT8  bLength;
    UINT8  bDescriptorType;
    UINT16 wTotalLength;
    UINT8  bNumInterfaces;
    UINT8  bConfigurationValue;
    UINT8  iConfiguration;
    UINT8  bmAttributes;
    UINT8  bMaxPower;
} UsbConfigDesc;

typedef struct ATTRIBUTE(packed) {
    UINT8  bLength;
    UINT8  bDescriptorType;
    UINT8  bInterfaceNumber;
    UINT8  bAlternateSetting;
    UINT8  bNumEndpoints;
    UINT8  bInterfaceClass;
    UINT8  bInterfaceSubClass;
    UINT8  bInterfaceProtocol;
    UINT8  iInterface;
} UsbInterfaceDesc;

typedef struct ATTRIBUTE(packed) {
    UINT8  bLength;
    UINT8  bDescriptorType;
    UINT8  bEndpointAddress;
    UINT8  bmAttributes;
    UINT16 wMaxPacketSize;
    UINT8  bInterval;
} UsbEndpointDesc;

typedef struct ATTRIBUTE(packed) {
    UINT8  bmRequestType;
    UINT8  bRequest;
    UINT16 wValue;
    UINT16 wIndex;
    UINT16 wLength;
} UsbSetupPacket;

typedef struct ATTRIBUTE(packed) {
    UINT8  bLength;
    UINT8  bDescriptorType;
    UINT8  bNbrPorts;
    UINT16 wHubCharacteristics;
    UINT8  bPwrOn2PwrGood;
    UINT8  bHubContrCurrent;
    UINT8  DeviceRemovable;
    UINT8  PortPwrCtrlMask;
} UsbHubDesc;

/* ==========================================================================
 * Runtime structures
 * ======================================================================= */
typedef struct UsbDevice       UsbDevice;
typedef struct UsbInterface    UsbInterface;
typedef struct UsbHostIface    UsbHostIface;
typedef struct UsbEndpoint     UsbEndpoint;
typedef struct UsbHcd          UsbHcd;
typedef struct Urb             Urb;
typedef struct UsbDriver       UsbDriver;

/*
 * Endpoint — runtime state of one endpoint on a device.
 *
 * The HCD attaches private per-URB data via Urb->HcPriv, and per-endpoint
 * state via Ep->HcPriv (e.g. OHCI: ED pointer, data toggle).
 */
struct UsbEndpoint {
    UsbEndpointDesc Desc;
    UINT8           Type;           /* USB_EP_* */
    UINT16          MaxPacket;
    UINT8           Interval;       /* frames (1..255) */
    UINT8           DataToggle;     /* 0 or 1, for bulk/int */
    UsbDevice      *Dev;
    VOID           *HcPriv;         /* HCD-specific (OHCI: ED*) */
    SpinLock        UrbLock;
    ListHead        UrbQueue;       /* pending URBs */
};

/*
 * Altsetting — one set of endpoints for an interface.
 */
struct UsbHostIface {
    UsbInterfaceDesc Desc;
    UsbEndpoint      Endpoints[USB_MAXENDPOINTS];
    UINT8            NumEndpoints;
};

/*
 * Interface — all altsettings of one interface number.
 */
struct UsbInterface {
    UsbHostIface     Altsetting[USB_MAXALTSETTING];
    UINT8            NumAltsetting;
    UINT8            CurAltsetting;
    UsbDriver       *Driver;
    VOID            *DriverPriv;
};

/*
 * Configuration — parsed config descriptor + all its interfaces.
 */
typedef struct UsbConfig {
    UsbConfigDesc    Desc;
    UsbInterface     Interfaces[USB_MAXINTERFACES];
    UINT8            NumInterfaces;
} UsbConfig;

/*
 * Device — runtime state of one USB device.
 */
struct UsbDevice {
    UINT8            DevNum;        /* address on bus (1..127) */
    UINT8            Speed;         /* USB_SPEED_* */
    UINT8            Port;          /* 1-based on parent hub */
    UINT8            MaxPacketSize0;
    UsbDeviceDesc    Descriptor;
    UsbConfig        Configs[USB_MAXCONFIG];
    UINT8            NumConfigs;
    UINT8            ActiveConfig;  /* 0 = unconfigured */
    UsbEndpoint      Ep0;           /* control endpoint */
    UsbHcd          *Hcd;
    UsbDevice       *ParentHub;
    CHAR             Manufacturer[USB_MAXSTRING];
    CHAR             Product[USB_MAXSTRING];
    CHAR             Serial[USB_MAXSTRING];
    BOOL             Enumerated;
    BOOL             Configured;
    BOOL             Disconnected;
    VOID            *DriverPriv;
    SysDevice       *SysDev;
    ListHead         Node;          /* in Hcd->Devices */
    SpinLock         Lock;
};

/*
 * URB — USB Request Block.
 *
 * Lifecycle:
 *   1. Caller allocates via UsbAllocUrb(), fills fields.
 *   2. UsbSubmitUrb() hands it to the HCD.
 *   3. HCD enqueues it on Ep->UrbQueue, programs hardware.
 *   4. On completion (IRQ or poll), HCD calls UrbComplete().
 *   5. UrbComplete() invokes urb->Complete callback and frees the URB
 *      if it was submitted with USBD_FREE_ON_COMPLETE.
 */
typedef enum {
    URB_STATE_IDLE       = 0,
    URB_STATE_SUBMITTED  = 1,
    URB_STATE_ACTIVE     = 2,
    URB_STATE_COMPLETE   = 3,
    URB_STATE_UNLINKING  = 4,
} UrbState;

typedef VOID (*UrbCompleteFn)(Urb *Urb);

struct Urb {
    /* Filled by caller before submit */
    UsbDevice      *Dev;
    UsbEndpoint    *Ep;             /* resolved by UsbSubmitUrb */
    UINT32          Pipe;           /* encoded endpoint */
    UINT32          TransferFlags;
    VOID           *TransferBuffer;
    UINT32          TransferLen;
    UINT32          ActualLen;
    UsbSetupPacket *SetupPacket;    /* for control only */
    UINT8           Interval;       /* for INT/ISO */
    UrbCompleteFn   Complete;
    VOID           *Context;

    /* Internal */
    UrbState        State;
    INT             Status;         /* 0 = ok, negative = error */
    BOOL            Active;
    BOOL            Unlinked;
    BOOL            FreeOnComplete;
    VOID           *HcPriv;         /* HCD-specific (OHCI: TD chain) */
    ListHead        UrbNode;        /* in endpoint's UrbQueue */
};

/* URB status codes (negative) */
#define USB_STATUS_OK           0
#define USB_STATUS_INPROGRESS  -115
#define USB_STATUS_ENOENT       -2
#define USB_STATUS_INVAL        -22
#define USB_STATUS_STALL        -32
#define USB_STATUS_NAK          -33
#define USB_STATUS_BABBLE       -42
#define USB_STATUS_TIMEOUT      -110
#define USB_STATUS_CANCELED     -125
#define USB_STATUS_IOERR        -5
#define USB_STATUS_SHUTDOWN     -108
#define USB_STATUS_NOSPC        -28
#define USB_STATUS_NOENERGY     -130

/* ==========================================================================
 * HCD (Host Controller Driver)
 * ======================================================================= */
typedef enum {
    HCD_GET_PORT_STATUS     = 1,
    HCD_SET_PORT_FEATURE    = 2,
    HCD_CLEAR_PORT_FEATURE  = 3,
    HCD_RESET_PORT          = 4,
} HcdHubControlType;

typedef struct UsbHcdOps {
    INT   (*Init)(UsbHcd *Hcd);
    VOID  (*Destroy)(UsbHcd *Hcd);
    INT   (*UrbEnqueue)(UsbHcd *Hcd, Urb *Urb);
    INT   (*UrbDequeue)(UsbHcd *Hcd, Urb *Urb);
    INT   (*EndpointEnable)(UsbHcd *Hcd, UsbEndpoint *Ep);
    INT   (*EndpointDisable)(UsbHcd *Hcd, UsbEndpoint *Ep);
    INT   (*HubStatusData)(UsbHcd *Hcd, UINT8 *Buf);
    INT   (*HubControl)(UsbHcd *Hcd, UINT16 Type, UINT16 Feature,
                        UINT16 Port, UINT8 *Buf, UINT16 Len);
    INT   (*AddressDevice)(UsbHcd *Hcd, UsbDevice *Dev, UINT8 Addr);
    INT   (*ResetPort)(UsbHcd *Hcd, UINT8 Port);
    VOID  (*IrqHandler)(UsbHcd *Hcd);
} UsbHcdOps;

struct UsbHcd {
    CHAR            Name[16];
    CONST UsbHcdOps *Ops;
    VOID           *Priv;           /* HCD-specific state */
    VOID           *MmioBase;
    UINT64          MmioPhys;
    UINT8           Irq;
    UINT32          Gsi;
    UINT8           Vector;
    UINT8           NumPorts;
    UINT8           NextDevNum;
    UINT32          Speed;          /* USB_SPEED_* */
    ListHead        Devices;
    ListHead        Drivers;
    SpinLock        Lock;
    SysDevice      *SysDev;
    ListHead        Node;           /* in global HcdList */
    BOOL            Initialized;
};

/* ==========================================================================
 * USB driver — matches devices by class OR vid/pid
 * ======================================================================= */
typedef struct UsbDeviceId {
    UINT16 IdVendor;
    UINT16 IdProduct;
    UINT8  bDeviceClass;
    UINT8  bDeviceSubClass;
    UINT8  bDeviceProtocol;
} UsbDeviceId;

#define USB_DEVICE_ID_MATCH_VID         0x0001
#define USB_DEVICE_ID_MATCH_PID         0x0002
#define USB_DEVICE_ID_MATCH_CLASS       0x0010
#define USB_DEVICE_ID_MATCH_SUBCLASS    0x0020
#define USB_DEVICE_ID_MATCH_PROTOCOL    0x0040

struct UsbDriver {
    CONST CHAR           *Name;
    CONST UsbDeviceId    *IdTable;
    INT   (*Probe)(UsbDevice *Dev, UsbInterface *Intf);
    VOID  (*Disconnect)(UsbDevice *Dev, UsbInterface *Intf);
    INT   (*Suspend)(UsbDevice *Dev, UsbInterface *Intf);
    INT   (*Resume)(UsbDevice *Dev, UsbInterface *Intf);
    ListHead Node;
};

/* ==========================================================================
 * Public API — core
 * ======================================================================= */
INT   UsbInit(VOID);
VOID  UsbRegisterHcd(UsbHcd *Hcd);
INT   UsbRegisterDriver(UsbDriver *Drv);
VOID  UsbUnregisterDriver(UsbDriver *Drv);

/* ==========================================================================
 * Public API — device
 * ======================================================================= */
UsbDevice *UsbAllocDev(UsbHcd *Hcd, UsbDevice *ParentHub,
                       UINT8 Port, UINT8 Speed);
VOID       UsbFreeDev(UsbDevice *Dev);
INT        UsbEnumerateDevice(UsbDevice *Dev);
UsbDevice *UsbFindDevice(UINT16 Vid, UINT16 Pid);
VOID       UsbDisconnectDevice(UsbDevice *Dev);

/* ==========================================================================
 * Public API — URB
 * ======================================================================= */
Urb *UsbAllocUrb(UINT32 IsoPkts);
VOID UsbFreeUrb(Urb *Urb);
INT  UsbSubmitUrb(Urb *Urb);
INT  UsbUnlinkUrb(Urb *Urb);
INT  UsbWaitUrb(Urb *Urb, UINT32 TimeoutMs);

/* ==========================================================================
 * Public API — synchronous helpers
 * ======================================================================= */
INT UsbControlMsg(UsbDevice *Dev, UINT32 Pipe,
                  UINT8 Request, UINT8 ReqType,
                  UINT16 Value, UINT16 Index,
                  VOID *Data, UINT16 Size, UINT32 TimeoutMs);
INT UsbBulkMsg(UsbDevice *Dev, UINT32 Pipe,
               VOID *Data, INT Len,
               UINT32 *ActualLen, UINT32 TimeoutMs);
INT UsbInterruptMsg(UsbDevice *Dev, UINT32 Pipe,
                    VOID *Data, INT Len,
                    UINT32 *ActualLen, UINT32 TimeoutMs);
INT UsbGetDescriptor(UsbDevice *Dev, UINT8 Type, UINT8 Index,
                     UINT16 LangId, VOID *Buf, UINT32 Len);
INT UsbSetAddress(UsbDevice *Dev, UINT8 Addr);
INT UsbSetConfiguration(UsbDevice *Dev, UINT8 Config);
INT UsbClearHalt(UsbDevice *Dev, UINT8 Endpoint);

/* ==========================================================================
 * Public API — hub
 * ======================================================================= */
INT  UsbHubInit(VOID);
INT  UsbHubProbe(UsbDevice *Dev, UsbInterface *Intf);
VOID UsbHubPollAll(VOID);

/* ==========================================================================
 * Public API — class drivers
 * ======================================================================= */
INT  UsbHidInit(VOID);
INT  UsbMassStorageInit(VOID);

/* ==========================================================================
 * Pipe encoding (Linux-style)
 *
 * Bits 0..6   : devnum
 * Bits 7..14  : endpoint number
 * Bit  15     : direction (1 = IN)
 * Bits 16..17 : speed
 * Bits 18..23 : maxpacket (6 bits — up to 64; for HS use separate field)
 * Bits 24..29 : type (CTRL/BULK/INT/ISO)
 * ======================================================================= */
#define USB_PIPE_DEVMASK    0x0000007FU
#define USB_PIPE_EPMASK     0x00007F00U
#define USB_PIPE_EP_SHIFT   8
#define USB_PIPE_DIR_IN     0x00008000U
#define USB_PIPE_SPEED_MASK 0x00030000U
#define USB_PIPE_SPEED_SHIFT 16
#define USB_PIPE_MPS_MASK   0x0FFC0000U
#define USB_PIPE_MPS_SHIFT  18
#define USB_PIPE_TYPE_MASK  0x3F000000U
#define USB_PIPE_TYPE_SHIFT 24

STATIC INLINE UINT32 UsbCreatePipe(UINT8 DevNum, UINT8 Ep, UINT8 Dir,
                                   UINT8 Speed, UINT16 MaxPkt, UINT8 Type) {
    return ((UINT32)DevNum)
         | ((UINT32)(Ep & 0x7F) << USB_PIPE_EP_SHIFT)
         | ((UINT32)(Dir ? 1 : 0) << 15)
         | ((UINT32)(Speed & 0x3) << USB_PIPE_SPEED_SHIFT)
         | ((UINT32)(MaxPkt & 0x3FF) << USB_PIPE_MPS_SHIFT)
         | ((UINT32)(Type & 0x3F) << USB_PIPE_TYPE_SHIFT);
}

STATIC INLINE UINT8  UsbPipeDevNum(UINT32 P)   { return P & USB_PIPE_DEVMASK; }
STATIC INLINE UINT8  UsbPipeEndpoint(UINT32 P) { return (P & USB_PIPE_EPMASK) >> USB_PIPE_EP_SHIFT; }
STATIC INLINE BOOL   UsbPipeDirIn(UINT32 P)    { return (P & USB_PIPE_DIR_IN) != 0; }
STATIC INLINE UINT8  UsbPipeSpeed(UINT32 P)    { return (P & USB_PIPE_SPEED_MASK) >> USB_PIPE_SPEED_SHIFT; }
STATIC INLINE UINT16 UsbPipeMaxPkt(UINT32 P)   { return (P & USB_PIPE_MPS_MASK) >> USB_PIPE_MPS_SHIFT; }
STATIC INLINE UINT8  UsbPipeType(UINT32 P)     { return (P & USB_PIPE_TYPE_MASK) >> USB_PIPE_TYPE_SHIFT; }

/* ==========================================================================
 * Global HCD list (for hub polling)
 * ======================================================================= */
EXTERN(ListHead, GHcdList);