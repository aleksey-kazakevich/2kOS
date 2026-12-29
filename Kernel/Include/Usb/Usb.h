#pragma once

#include <Lib/StdArg.h>
#include <Io/StdOut.h>
#include <Lib/StdIo.h>
#include <SysDevice.h>
#include <SpinLock.h>
#include <CmdLine.h>
#include <Types.h>
#include <List.h>

/* ==========================================================================
 * USB 2.0 / 3.0 constants
 * ======================================================================= */
#define USB_MAXCHILDREN         31
#define USB_MAXINTERFACES       8
#define USB_MAXALTSETTING       2
#define USB_MAXENDPOINTS        16
#define USB_MAXCONFIG           4
#define USB_MAXSTRING           128
#define USB_MAXDEVNUM           127

#define USB_SPEED_UNKNOWN       0
#define USB_SPEED_LOW           1
#define USB_SPEED_FULL          2
#define USB_SPEED_HIGH          3
#define USB_SPEED_SUPER         5
#define USB_SPEED_SUPER_PLUS    6

#define USB_DIR_OUT             0x00
#define USB_DIR_IN              0x80

#define USB_TYPE_STANDARD       0x00
#define USB_TYPE_CLASS          0x20
#define USB_TYPE_VENDOR         0x40

#define USB_RECIP_DEVICE        0x00
#define USB_RECIP_INTERFACE     0x01
#define USB_RECIP_ENDPOINT      0x02
#define USB_RECIP_OTHER         0x03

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

#define USB_DT_DEVICE           0x01
#define USB_DT_CONFIG           0x02
#define USB_DT_STRING           0x03
#define USB_DT_INTERFACE        0x04
#define USB_DT_ENDPOINT         0x05
#define USB_DT_DEVICE_QUALIFIER 0x06
#define USB_DT_OTHER_SPEED      0x07
#define USB_DT_HID              0x21
#define USB_DT_HUB              0x29
#define USB_DT_SS_HUB           0x2A
#define USB_DT_SS_EP_COMPANION  0x30

#define USB_EP_CONTROL          0
#define USB_EP_ISOCHRONOUS      1
#define USB_EP_BULK             2
#define USB_EP_INTERRUPT        3

#define USB_CLASS_PER_INTERFACE     0x00
#define USB_CLASS_AUDIO             0x01
#define USB_CLASS_COMM              0x02
#define USB_CLASS_HID               0x03
#define USB_CLASS_PRINTER           0x07
#define USB_CLASS_MASS_STORAGE      0x08
#define USB_CLASS_HUB               0x09
#define USB_CLASS_CDC_DATA          0x0A
#define USB_CLASS_VIDEO             0x0E
#define USB_CLASS_VENDOR_SPEC       0xFF

#define USB_DEVICE_REMOTE_WAKEUP    1
#define USB_ENDPOINT_HALT           0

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

#define USB_PORT_STAT_CONNECTION    0x0001
#define USB_PORT_STAT_ENABLE        0x0002
#define USB_PORT_STAT_SUSPEND       0x0004
#define USB_PORT_STAT_OVERCURRENT   0x0008
#define USB_PORT_STAT_RESET         0x0010
#define USB_PORT_STAT_POWER         0x0100
#define USB_PORT_STAT_LOW_SPEED     0x0200
#define USB_PORT_STAT_HIGH_SPEED    0x0400
/* Private bit: SuperSpeed (xHCI root hub reports it here). */
#define USB_PORT_STAT_SUPER_SPEED   0x0800

#define USB_PORT_STAT_C_CONNECTION  0x0001
#define USB_PORT_STAT_C_ENABLE      0x0002
#define USB_PORT_STAT_C_SUSPEND     0x0004
#define USB_PORT_STAT_C_OVERCURRENT 0x0008
#define USB_PORT_STAT_C_RESET       0x0010

/* ==========================================================================
 * On-wire descriptors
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
    UINT8 bLength;
    UINT8 bDescriptorType;
    UINT8 bInterfaceNumber;
    UINT8 bAlternateSetting;
    UINT8 bNumEndpoints;
    UINT8 bInterfaceClass;
    UINT8 bInterfaceSubClass;
    UINT8 bInterfaceProtocol;
    UINT8 iInterface;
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
typedef struct UsbDevice    UsbDevice;
typedef struct UsbInterface UsbInterface;
typedef struct UsbHostIface UsbHostIface;
typedef struct UsbEndpoint  UsbEndpoint;
typedef struct UsbHcd       UsbHcd;
typedef struct Urb          Urb;
typedef struct UsbDriver    UsbDriver;

struct UsbEndpoint {
    UsbEndpointDesc Desc;
    UINT8           Type;
    UINT16          MaxPacket;
    UINT8           Interval;
    UINT8           MaxBurst;      /* SS companion */
    UINT8           DataToggle;
    UsbDevice      *Dev;
    VOID           *HcPriv;
    SpinLock        UrbLock;
    ListHead        UrbQueue;
};

struct UsbHostIface {
    UsbInterfaceDesc Desc;
    UsbEndpoint      Endpoints[USB_MAXENDPOINTS];
    UINT8            NumEndpoints;
};

struct UsbInterface {
    UsbHostIface Altsetting[USB_MAXALTSETTING];
    UINT8        NumAltsetting;
    UINT8        CurAltsetting;
    UsbDriver   *Driver;
    VOID        *DriverPriv;
};

typedef struct UsbConfig {
    UsbConfigDesc Desc;
    UsbInterface  Interfaces[USB_MAXINTERFACES];
    UINT8         NumInterfaces;
} UsbConfig;

struct UsbDevice {
    UINT8          DevNum;
    UINT8          Speed;
    UINT8          Port;           /* port on parent hub */
    UINT8          RootPort;       /* top-level root port (for xHCI slot ctx) */
    UINT32         RouteString;    /* xHCI route string */
    UINT8          MaxPacketSize0;
    UsbDeviceDesc  Descriptor;
    UsbConfig      Configs[USB_MAXCONFIG];
    UINT8          NumConfigs;
    UINT8          ActiveConfig;
    UsbEndpoint    Ep0;
    UsbHcd        *Hcd;
    UsbDevice     *ParentHub;      /* NULL = attached to root hub */
    CHAR           Manufacturer[USB_MAXSTRING];
    CHAR           Product[USB_MAXSTRING];
    CHAR           Serial[USB_MAXSTRING];
    BOOL           Enumerated;
    BOOL           Configured;
    BOOL           Disconnected;
    VOID          *DriverPriv;     /* class driver */
    VOID          *HcPriv;         /* HCD (xHCI slot) */
    SysDevice     *SysDev;
    ListHead       Node;
    SpinLock       Lock;
};

typedef enum {
    URB_STATE_IDLE = 0,
    URB_STATE_SUBMITTED,
    URB_STATE_ACTIVE,
    URB_STATE_COMPLETE,
    URB_STATE_UNLINKING,
} UrbState;

typedef VOID (*UrbCompleteFn)(Urb *Urb);

struct Urb {
    UsbDevice      *Dev;
    UsbEndpoint    *Ep;
    UINT32          Pipe;
    UINT32          TransferFlags;
    VOID           *TransferBuffer;
    UINT32          TransferLen;
    UINT32          ActualLen;
    UsbSetupPacket *SetupPacket;
    UINT8           Interval;
    UrbCompleteFn   Complete;
    VOID           *Context;
    UrbState        State;
    INT             Status;
    BOOL            Active;
    BOOL            Unlinked;
    BOOL            FreeOnComplete;
    VOID           *HcPriv;
    ListHead        UrbNode;
};

#define USB_STATUS_OK           0
#define USB_STATUS_INPROGRESS  -115
#define USB_STATUS_ENOENT      -2
#define USB_STATUS_INVAL       -22
#define USB_STATUS_STALL       -32
#define USB_STATUS_NAK         -33
#define USB_STATUS_TIMEOUT     -110
#define USB_STATUS_CANCELED    -125
#define USB_STATUS_IOERR       -5
#define USB_STATUS_SHUTDOWN    -108

/* ==========================================================================
 * HCD
 * ======================================================================= */
typedef enum {
    HCD_GET_PORT_STATUS = 1,
    HCD_SET_PORT_FEATURE,
    HCD_CLEAR_PORT_FEATURE,
    HCD_RESET_PORT,
} HcdHubControlType;

typedef struct UsbHcdOps {
    /* xHCI-style device lifecycle (controller does the addressing). */
    INT  (*DeviceInit)(UsbHcd *Hcd, UsbDevice *Dev);
    INT  (*DeviceUpdateEp0)(UsbHcd *Hcd, UsbDevice *Dev);
    INT  (*DeviceConfigure)(UsbHcd *Hcd, UsbDevice *Dev);
    VOID (*DeviceDestroy)(UsbHcd *Hcd, UsbDevice *Dev);
    INT  (*UrbEnqueue)(UsbHcd *Hcd, Urb *Urb);
    INT  (*UrbDequeue)(UsbHcd *Hcd, Urb *Urb);
    INT  (*HubControl)(UsbHcd *Hcd, UINT16 Type, UINT16 Feature,
                       UINT16 Port, UINT8 *Buf, UINT16 Len);
    VOID (*Poll)(UsbHcd *Hcd);        /* process events, no EOI */
    VOID (*IrqHandler)(UsbHcd *Hcd);  /* Poll + EOI */
} UsbHcdOps;

struct UsbHcd {
    CHAR            Name[16];
    CONST UsbHcdOps *Ops;
    VOID           *Priv;
    VOID           *MmioBase;
    UINT64          MmioPhys;
    UINT8           Irq;
    UINT32          Gsi;
    UINT8           Vector;
    UINT8           NumPorts;
    UINT8           NextDevNum;
    UINT32          Speed;
    ListHead        Devices;
    ListHead        Drivers;
    SpinLock        Lock;
    SysDevice      *SysDev;
    ListHead        Node;
    BOOL            Initialized;
};

/* ==========================================================================
 * Class drivers
 * ======================================================================= */
typedef struct UsbDeviceId {
    UINT16 IdVendor;
    UINT16 IdProduct;
    UINT8  bDeviceClass;
    UINT8  bDeviceSubClass;
    UINT8  bDeviceProtocol;
} UsbDeviceId;

struct UsbDriver {
    CONST CHAR        *Name;
    CONST UsbDeviceId *IdTable;
    INT  (*Probe)(UsbDevice *Dev, UsbInterface *Intf);
    VOID (*Disconnect)(UsbDevice *Dev, UsbInterface *Intf);
    ListHead Node;
};

/* ==========================================================================
 * Core API
 * ======================================================================= */
INT   UsbInit(VOID);
VOID  UsbRegisterHcd(UsbHcd *Hcd);
INT   UsbRegisterDriver(UsbDriver *Drv);
VOID  UsbUnregisterDriver(UsbDriver *Drv);

UsbDevice *UsbAllocDev(UsbHcd *Hcd, UsbDevice *ParentHub,
                       UINT8 Port, UINT8 Speed);
VOID       UsbFreeDev(UsbDevice *Dev);
INT        UsbEnumerateDevice(UsbDevice *Dev);
UsbDevice *UsbFindDevice(UINT16 Vid, UINT16 Pid);
VOID       UsbDisconnectDevice(UsbDevice *Dev);

Urb *UsbAllocUrb(UINT32 IsoPkts);
VOID UsbFreeUrb(Urb *Urb);
INT  UsbSubmitUrb(Urb *Urb);
INT  UsbUnlinkUrb(Urb *Urb);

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
INT UsbSetConfiguration(UsbDevice *Dev, UINT8 Config);
INT UsbClearHalt(UsbDevice *Dev, UINT8 Endpoint);

INT  UsbHubInit(VOID);
VOID UsbHubPollAll(VOID);
INT  UsbMassStorageInit(VOID);

/* ==========================================================================
 * Pipe encoding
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

EXTERN(ListHead, GHcdList);

// Classes
INT UsbMassStorageInit(VOID);



STATIC INLINE VOID UsbLog(CONST CHAR *Fmt, ...) {
    if (!Fmt) return;
    if (CmdLineIsFlagSet("nousblog") || CmdLineIsFlagSet("NOUSBLOG")) return;

    CHAR Buffer[1024];
    VA_LIST Args;
    VaStart(Args, Fmt);
    INT Result = VsnPrintf(Buffer, sizeof(Buffer), Fmt, Args);
    VaEnd(Args);
    if (Result <= 0) return;

    StdOutPrintf("%s", Buffer);
}