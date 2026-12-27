#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Usb/UsbHub.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <Usb/Usb.h>
#include <Return.h>

ListHead GHcdList;
STATIC ListHead GDriverList;
STATIC SpinLock GCoreLock;
STATIC BOOL     GCoreInit = FALSE;
STATIC UINT8    GDevNumBitmap[16];
STATIC SysDevice *GUsbBusRoot = NULLPTR;

/* ==========================================================================
 * SysDevice
 * ======================================================================= */
STATIC SysDevice *UsbEnsureBusRoot(VOID) {
    if (GUsbBusRoot) return GUsbBusRoot;
    SysDevice *Root = SysDeviceGetRoot();
    if (!Root) return NULLPTR;
    GUsbBusRoot = SysDeviceCreate(Root, "USB", "USB bus", SYSDEV_TYPE_BUS);
    if (GUsbBusRoot) SysDeviceSetState(GUsbBusRoot, SYSDEV_STATE_ENABLED);
    return GUsbBusRoot;
}

STATIC CONST CHAR *UsbSpeedName(UINT8 Speed) {
    switch (Speed) {
    case USB_SPEED_LOW:        return "low";
    case USB_SPEED_FULL:       return "full";
    case USB_SPEED_HIGH:       return "high";
    case USB_SPEED_SUPER:      return "super";
    case USB_SPEED_SUPER_PLUS: return "super+";
    default:                   return "?";
    }
}

STATIC VOID UsbDeviceRegisterSysDev(UsbDevice *Dev) {
    if (!Dev || Dev->SysDev) return;
    SysDevice *Parent = NULLPTR;
    if (Dev->ParentHub && Dev->ParentHub->SysDev)
        Parent = Dev->ParentHub->SysDev;
    else if (Dev->Hcd && Dev->Hcd->SysDev)
        Parent = Dev->Hcd->SysDev;
    else
        Parent = UsbEnsureBusRoot();
    if (!Parent) return;

    CHAR Name[32], Desc[96];
    SnPrintf(Name, sizeof(Name), "dev%u", Dev->DevNum);
    if (Dev->Product[0])
        SnPrintf(Desc, sizeof(Desc), "%s (%04x:%04x)",
                 Dev->Product, Dev->Descriptor.idVendor,
                 Dev->Descriptor.idProduct);
    else
        SnPrintf(Desc, sizeof(Desc), "USB device %04x:%04x",
                 Dev->Descriptor.idVendor, Dev->Descriptor.idProduct);

    SysDeviceType Type = SYSDEV_TYPE_UNKNOWN;
    if (Dev->Descriptor.bDeviceClass == USB_CLASS_HUB)
        Type = SYSDEV_TYPE_BUS;
    else if (Dev->Descriptor.bDeviceClass == USB_CLASS_MASS_STORAGE)
        Type = SYSDEV_TYPE_STORAGE;

    Dev->SysDev = SysDeviceCreate(Parent, Name, Desc, Type);
    if (!Dev->SysDev) return;
    SysDeviceSetPropHex(Dev->SysDev, "vendor", Dev->Descriptor.idVendor);
    SysDeviceSetPropHex(Dev->SysDev, "device", Dev->Descriptor.idProduct);
    SysDeviceSetPropU32(Dev->SysDev, "devnum", Dev->DevNum);
    SysDeviceSetPropU32(Dev->SysDev, "port", Dev->Port);
    SysDeviceSetProp(Dev->SysDev, "speed", UsbSpeedName(Dev->Speed));
    SysDeviceSetPropU32(Dev->SysDev, "class", Dev->Descriptor.bDeviceClass);
    if (Dev->Manufacturer[0])
        SysDeviceSetProp(Dev->SysDev, "manufacturer", Dev->Manufacturer);
    if (Dev->Product[0])
        SysDeviceSetProp(Dev->SysDev, "product", Dev->Product);
    SysDeviceSetState(Dev->SysDev, SYSDEV_STATE_ENABLED);
}

/* ==========================================================================
 * DevNum allocator
 * ======================================================================= */
STATIC INT UsbAllocDevNum(VOID) {
    for (INT I = 1; I < USB_MAXDEVNUM; I++) {
        if (!(GDevNumBitmap[I / 8] & (1U << (I % 8)))) {
            GDevNumBitmap[I / 8] |= (1U << (I % 8));
            return I;
        }
    }
    return -1;
}

STATIC VOID UsbFreeDevNum(UINT8 Num) {
    if (Num == 0 || Num >= USB_MAXDEVNUM) return;
    GDevNumBitmap[Num / 8] &= ~(1U << (Num % 8));
}

/* ==========================================================================
 * Init / HCD registration
 * ======================================================================= */
INT UsbInit(VOID) {
    if (GCoreInit) return SUCCESS;
    ListInit(&GHcdList);
    ListInit(&GDriverList);
    SpinLockInit(&GCoreLock);
    MemSet(GDevNumBitmap, 0, sizeof(GDevNumBitmap));
    GDevNumBitmap[0] |= 1U;
    GCoreInit = TRUE;
    StdOutPrintf("usb: core initialized\n");
    return SUCCESS;
}

STATIC VOID UsbCreateRootHub(UsbHcd *Hcd) {
    if (!Hcd || Hcd->NumPorts == 0) return;
	UINT8 RhSpeed = USB_SPEED_HIGH;
	if (Hcd->Speed == USB_SPEED_SUPER || Hcd->Speed == USB_SPEED_SUPER_PLUS) {
    	RhSpeed = Hcd->Speed;
	}
	UsbDevice *Rh = UsbAllocDev(Hcd, NULLPTR, 0, RhSpeed);
    if (!Rh) return;
    Rh->Descriptor.bLength            = sizeof(UsbDeviceDesc);
    Rh->Descriptor.bDescriptorType    = USB_DT_DEVICE;
    Rh->Descriptor.bcdUSB             = 0x0300;
    Rh->Descriptor.bDeviceClass       = USB_CLASS_HUB;
    Rh->Descriptor.bMaxPacketSize0    = 64;
    Rh->Descriptor.idVendor           = 0x1D6B;
    Rh->Descriptor.idProduct          = 0x0003;
    Rh->Descriptor.bNumConfigurations = 1;
    Rh->MaxPacketSize0 = 64;
    Rh->Ep0.MaxPacket = 64;
    Rh->RootPort = 0;

    UsbConfig *Cfg = &Rh->Configs[0];
    Cfg->Desc.bLength = sizeof(UsbConfigDesc);
    Cfg->Desc.bDescriptorType = USB_DT_CONFIG;
    Cfg->Desc.wTotalLength = sizeof(UsbConfigDesc) + sizeof(UsbInterfaceDesc);
    Cfg->Desc.bNumInterfaces = 1;
    Cfg->Desc.bConfigurationValue = 1;
    Cfg->NumInterfaces = 1;
    UsbInterface *Intf = &Cfg->Interfaces[0];
    Intf->Altsetting[0].Desc.bLength = sizeof(UsbInterfaceDesc);
    Intf->Altsetting[0].Desc.bDescriptorType = USB_DT_INTERFACE;
    Intf->Altsetting[0].Desc.bInterfaceClass = USB_CLASS_HUB;
    Intf->NumAltsetting = 1;
    Rh->NumConfigs = 1;
    Rh->ActiveConfig = 1;
    Rh->Enumerated = TRUE;
    Rh->Configured = TRUE;
    StrnCpy(Rh->Manufacturer, "2kOS", sizeof(Rh->Manufacturer));
    SnPrintf(Rh->Product, sizeof(Rh->Product), "%s Root Hub", Hcd->Name);

    UINTPTR F = SpinLockAcquireIrq(&Hcd->Lock);
    Rh->DevNum = 0;   /* root hub is virtual, no bus address */
    ListAddTail(&Hcd->Devices, &Rh->Node);
    SpinLockReleaseIrq(&Hcd->Lock, F);
    UsbDeviceRegisterSysDev(Rh);

    ListHead *Pos;
    ListForEach(Pos, &GDriverList) {
        UsbDriver *Drv = ListEntry(Pos, UsbDriver, Node);
        if (Drv->Probe && Drv->Probe(Rh, Intf) == SUCCESS) {
            Intf->Driver = Drv;
            break;
        }
    }
}

VOID UsbRegisterHcd(UsbHcd *Hcd) {
    if (!Hcd) return;
    UINTPTR F = SpinLockAcquireIrq(&GCoreLock);
    ListHead *Pos;
    ListForEach(Pos, &GHcdList) {
        if (ListEntry(Pos, UsbHcd, Node) == Hcd) {
            SpinLockReleaseIrq(&GCoreLock, F);
            return;
        }
    }
    ListInit(&Hcd->Devices);
    ListInit(&Hcd->Drivers);
    SpinLockInit(&Hcd->Lock);
    Hcd->NextDevNum = 1;
    ListAddTail(&GHcdList, &Hcd->Node);
    SpinLockReleaseIrq(&GCoreLock, F);

    SysDevice *Bus = UsbEnsureBusRoot();
    if (Bus) {
        Hcd->SysDev = SysDeviceCreate(Bus, Hcd->Name,
                                      "USB Host Controller",
                                      SYSDEV_TYPE_CONTROLLER);
        if (Hcd->SysDev) {
            SysDeviceSetPropU32(Hcd->SysDev, "ports", Hcd->NumPorts);
            SysDeviceSetState(Hcd->SysDev, SYSDEV_STATE_ENABLED);
        }
    }
    StdOutPrintf("usb: registered HCD '%s' (%u ports)\n",
                 Hcd->Name, Hcd->NumPorts);
    UsbCreateRootHub(Hcd);
}

/* ==========================================================================
 * Driver registration / matching
 * ======================================================================= */
STATIC BOOL UsbIdMatch(CONST UsbDeviceId *Id, UsbDevice *Dev,
                       UsbInterface *Intf) {
    UINT8 IntfClass = Intf->Altsetting[0].Desc.bInterfaceClass;
    UINT8 IntfSub   = Intf->Altsetting[0].Desc.bInterfaceSubClass;
    UINT8 IntfProto = Intf->Altsetting[0].Desc.bInterfaceProtocol;
    if (Id->IdVendor && Id->IdVendor != Dev->Descriptor.idVendor) return FALSE;
    if (Id->IdProduct && Id->IdProduct != Dev->Descriptor.idProduct) return FALSE;
    if (Id->bDeviceClass && Id->bDeviceClass != IntfClass &&
        Id->bDeviceClass != Dev->Descriptor.bDeviceClass) return FALSE;
    if (Id->bDeviceSubClass && Id->bDeviceSubClass != IntfSub) return FALSE;
    if (Id->bDeviceProtocol && Id->bDeviceProtocol != IntfProto) return FALSE;
    return TRUE;
}

STATIC VOID UsbProbeDrivers(UsbDevice *Dev) {
    ListHead *Pos;
    ListForEach(Pos, &GDriverList) {
        UsbDriver *Drv = ListEntry(Pos, UsbDriver, Node);
        if (!Drv->Probe || !Drv->IdTable) continue;
        for (UINT32 I = 0; I < Dev->NumConfigs; I++) {
            UsbConfig *Cfg = &Dev->Configs[I];
            for (UINT32 J = 0; J < Cfg->NumInterfaces; J++) {
                UsbInterface *Intf = &Cfg->Interfaces[J];
                if (Intf->Driver) continue;
                for (INT K = 0; ; K++) {
                    CONST UsbDeviceId *Id = &Drv->IdTable[K];
                    if (!Id->IdVendor && !Id->IdProduct && !Id->bDeviceClass)
                        break;
                    if (UsbIdMatch(Id, Dev, Intf)) {
                        if (Drv->Probe(Dev, Intf) == SUCCESS) {
                            Intf->Driver = Drv;
                            StdOutPrintf("usb: %s bound to dev %u intf %u\n",
                                         Drv->Name, Dev->DevNum, J);
                        }
                        break;
                    }
                }
            }
        }
    }
}

INT UsbRegisterDriver(UsbDriver *Drv) {
    if (!Drv || !Drv->Name) return INCORRECT_VALUE;
    UINTPTR F = SpinLockAcquireIrq(&GCoreLock);
    ListAddTail(&GDriverList, &Drv->Node);
    SpinLockReleaseIrq(&GCoreLock, F);
    ListHead *Hpos;
    ListForEach(Hpos, &GHcdList) {
        UsbHcd *Hcd = ListEntry(Hpos, UsbHcd, Node);
        ListHead *Dpos;
        ListForEach(Dpos, &Hcd->Devices) {
            UsbDevice *Dev = ListEntry(Dpos, UsbDevice, Node);
            if (Dev->Enumerated) UsbProbeDrivers(Dev);
        }
    }
    return SUCCESS;
}

VOID UsbUnregisterDriver(UsbDriver *Drv) {
    if (!Drv) return;
    UINTPTR F = SpinLockAcquireIrq(&GCoreLock);
    ListDel(&Drv->Node);
    SpinLockReleaseIrq(&GCoreLock, F);
}

/* ==========================================================================
 * Device alloc / free
 * ======================================================================= */
UsbDevice *UsbAllocDev(UsbHcd *Hcd, UsbDevice *ParentHub,
                       UINT8 Port, UINT8 Speed) {
    if (!Hcd) return NULLPTR;
    UsbDevice *Dev = (UsbDevice *)MemoryAllocate(sizeof(UsbDevice));
    if (!Dev) return NULLPTR;
    MemSet(Dev, 0, sizeof(*Dev));
    SpinLockInit(&Dev->Lock);
    Dev->Hcd = Hcd;
    Dev->ParentHub = ParentHub;
    Dev->Port = Port;
    Dev->Speed = Speed;
    BOOL OnRoot = (!ParentHub || !ParentHub->ParentHub);
    Dev->RootPort    = OnRoot ? Port : ParentHub->RootPort;
    Dev->RouteString = OnRoot ? 0 : ((ParentHub->RouteString << 4) | Port);
    Dev->MaxPacketSize0 = 8;
    Dev->Ep0.Type = USB_EP_CONTROL;
    Dev->Ep0.MaxPacket = 8;
    Dev->Ep0.Dev = Dev;
    ListInit(&Dev->Ep0.UrbQueue);
    SpinLockInit(&Dev->Ep0.UrbLock);
    return Dev;
}

VOID UsbFreeDev(UsbDevice *Dev) {
    if (!Dev) return;
    if (Dev->SysDev) { SysDeviceDestroy(Dev->SysDev); Dev->SysDev = NULLPTR; }
    if (Dev->Hcd && Dev->Hcd->Ops && Dev->Hcd->Ops->DeviceDestroy && Dev->HcPriv)
        Dev->Hcd->Ops->DeviceDestroy(Dev->Hcd, Dev);
    if (Dev->DevNum) UsbFreeDevNum(Dev->DevNum);
    UINTPTR F = SpinLockAcquireIrq(&Dev->Hcd->Lock);
    ListDel(&Dev->Node);
    SpinLockReleaseIrq(&Dev->Hcd->Lock, F);
    MemoryFree(Dev);
}

VOID UsbDisconnectDevice(UsbDevice *Dev) {
    if (!Dev) return;
    UINTPTR F = SpinLockAcquireIrq(&Dev->Lock);
    if (Dev->Disconnected) {
        SpinLockReleaseIrq(&Dev->Lock, F);
        return;
    }
    Dev->Disconnected = TRUE;
    SpinLockReleaseIrq(&Dev->Lock, F);

    for (UINT32 I = 0; I < Dev->NumConfigs; I++) {
        UsbConfig *Cfg = &Dev->Configs[I];
        for (UINT32 J = 0; J < Cfg->NumInterfaces; J++) {
            UsbInterface *Intf = &Cfg->Interfaces[J];
            if (Intf->Driver && Intf->Driver->Disconnect) {
                Intf->Driver->Disconnect(Dev, Intf);
                Intf->Driver = NULLPTR;
            }
        }
    }
    StdOutPrintf("usb: device %u disconnected\n", Dev->DevNum);
    UsbFreeDev(Dev);
}

/* ==========================================================================
 * String descriptors
 * ======================================================================= */
STATIC VOID UsbReadString(UsbDevice *Dev, UINT8 Index, CHAR *Out, UINT32 Max) {
    if (!Out || Max < 2 || Index == 0) { Out[0] = '\0'; return; }
    UINT8 Buf[256];
    INT Rc = UsbGetDescriptor(Dev, USB_DT_STRING, Index, 0x0409,
                              Buf, sizeof(Buf));
    if (Rc < 2 || Buf[0] < 2) { Out[0] = '\0'; return; }
    UINT32 Len = (Buf[0] - 2) / 2;
    UINT32 K = 0;
    for (UINT32 I = 0; I < Len && K + 3 < Max; I++) {
        UINT16 C = (UINT16)Buf[2 + I * 2] | ((UINT16)Buf[3 + I * 2] << 8);
        if (C < 0x80) Out[K++] = (CHAR)C;
        else if (C < 0x800) {
            Out[K++] = (CHAR)(0xC0 | (C >> 6));
            Out[K++] = (CHAR)(0x80 | (C & 0x3F));
        } else {
            Out[K++] = (CHAR)(0xE0 | (C >> 12));
            Out[K++] = (CHAR)(0x80 | ((C >> 6) & 0x3F));
            Out[K++] = (CHAR)(0x80 | (C & 0x3F));
        }
    }
    Out[K] = '\0';
}

/* ==========================================================================
 * Config parser
 * ======================================================================= */
STATIC INT UsbParseConfig(UsbDevice *Dev, UINT8 *Buf, UINT32 Len,
                          UsbConfig *Cfg) {
    if (Len < sizeof(UsbConfigDesc)) return IO_ERROR;
    MemCpy(&Cfg->Desc, Buf, sizeof(UsbConfigDesc));
    Cfg->NumInterfaces = 0;
    UINT32 Off = Cfg->Desc.bLength;
    UINT32 Total = Cfg->Desc.wTotalLength;
    if (Total > Len) Total = Len;
    UsbInterface *CurIntf = NULLPTR;
    UsbEndpoint *CurEp = NULLPTR;
    while (Off + 2 <= Total) {
        UINT8 Type = Buf[Off + 1];
        UINT8 DescLen = Buf[Off];
        if (DescLen < 2 || Off + DescLen > Total) break;
        if (Type == USB_DT_INTERFACE && DescLen >= sizeof(UsbInterfaceDesc)) {
            if (Cfg->NumInterfaces >= USB_MAXINTERFACES) break;
            CurIntf = &Cfg->Interfaces[Cfg->NumInterfaces];
            MemSet(CurIntf, 0, sizeof(*CurIntf));
            MemCpy(&CurIntf->Altsetting[0].Desc, Buf + Off,
                   sizeof(UsbInterfaceDesc));
            CurIntf->NumAltsetting = 1;
            CurIntf->CurAltsetting = 0;
            Cfg->NumInterfaces++;
            CurEp = NULLPTR;
        } else if (Type == USB_DT_ENDPOINT &&
                   DescLen >= sizeof(UsbEndpointDesc) && CurIntf) {
            UsbHostIface *Hi = &CurIntf->Altsetting[CurIntf->CurAltsetting];
            if (Hi->NumEndpoints < USB_MAXENDPOINTS) {
                UsbEndpoint *Ep = &Hi->Endpoints[Hi->NumEndpoints];
                MemCpy(&Ep->Desc, Buf + Off, sizeof(UsbEndpointDesc));
                Ep->Dev = Dev;
                Ep->Type = Ep->Desc.bmAttributes & 0x03;
                Ep->MaxPacket = Ep->Desc.wMaxPacketSize & 0x7FF;
                Ep->Interval = Ep->Desc.bInterval;
                Ep->MaxBurst = 0;
                ListInit(&Ep->UrbQueue);
                SpinLockInit(&Ep->UrbLock);
                Hi->NumEndpoints++;
                CurEp = Ep;
            }
        } else if (Type == USB_DT_SS_EP_COMPANION && CurEp && DescLen >= 3) {
            CurEp->MaxBurst = Buf[Off + 2];
        }
        Off += DescLen;
    }
    return SUCCESS;
}

/* ==========================================================================
 * Enumeration (xHCI-style: controller addresses the device)
 * ======================================================================= */
INT UsbEnumerateDevice(UsbDevice *Dev) {
    if (!Dev || !Dev->Hcd) return INCORRECT_VALUE;
    UsbHcd *Hcd = Dev->Hcd;
    INT Rc;

    INT Num = UsbAllocDevNum();
    if (Num < 0) return NO_MEMORY;
    Dev->DevNum = (UINT8)Num;

    /* 1. Controller-side: enable slot, address device, EP0. */
    if (Hcd->Ops->DeviceInit) {
        Rc = Hcd->Ops->DeviceInit(Hcd, Dev);
        if (Rc != SUCCESS) { UsbFreeDevNum(Dev->DevNum); return Rc; }
    }

    /* 2. First 8 bytes of device descriptor -> real MPS0. */
    UsbDeviceDesc Partial;
    Rc = UsbGetDescriptor(Dev, USB_DT_DEVICE, 0, 0, &Partial, 8);
    if (Rc < 8) return (Rc < 0) ? Rc : IO_ERROR;
	UINT16 Mps0 = Partial.bMaxPacketSize0;
	if (Dev->Speed >= USB_SPEED_SUPER)
    	Mps0 = (Mps0 < 16) ? (UINT16)(1u << Mps0) : 64;
	if (Mps0 == 0) Mps0 = 8;
	Dev->MaxPacketSize0 = (UINT8)(Mps0 > 255 ? 255 : Mps0);
	Dev->Ep0.MaxPacket  = Mps0;
    if (Hcd->Ops->DeviceUpdateEp0)
        Hcd->Ops->DeviceUpdateEp0(Hcd, Dev);

    /* 3. Full device descriptor. */
    Rc = UsbGetDescriptor(Dev, USB_DT_DEVICE, 0, 0,
                          &Dev->Descriptor, sizeof(Dev->Descriptor));
    if (Rc < (INT)sizeof(Dev->Descriptor))
        return (Rc < 0) ? Rc : IO_ERROR;

    /* 4. Strings. */
    UsbReadString(Dev, Dev->Descriptor.iManufacturer,
                  Dev->Manufacturer, sizeof(Dev->Manufacturer));
    UsbReadString(Dev, Dev->Descriptor.iProduct,
                  Dev->Product, sizeof(Dev->Product));
    UsbReadString(Dev, Dev->Descriptor.iSerialNumber,
                  Dev->Serial, sizeof(Dev->Serial));

    /* 5. Configurations. */
    Dev->NumConfigs = 0;
    for (UINT8 I = 0;
         I < Dev->Descriptor.bNumConfigurations && I < USB_MAXCONFIG; I++) {
        UINT8 CfgBuf[512];
        Rc = UsbGetDescriptor(Dev, USB_DT_CONFIG, I, 0,
                              CfgBuf, sizeof(CfgBuf));
        if (Rc < (INT)sizeof(UsbConfigDesc)) continue;
        UsbConfig *Cfg = &Dev->Configs[Dev->NumConfigs];
        if (UsbParseConfig(Dev, CfgBuf, (UINT32)Rc, Cfg) == SUCCESS)
            Dev->NumConfigs++;
    }

    /* 6. SET_CONFIGURATION (device side). */
    if (Dev->NumConfigs > 0) {
        Rc = UsbSetConfiguration(Dev, Dev->Configs[0].Desc.bConfigurationValue);
        if (Rc == SUCCESS) {
            Dev->ActiveConfig = Dev->Configs[0].Desc.bConfigurationValue;
            Dev->Configured = TRUE;
        } else {
            StdWarnPrintf("usb: SET_CONFIGURATION failed (%d)\n", Rc);
        }
    }

    /* 7. Controller-side: configure non-control endpoints. */
    if (Hcd->Ops->DeviceConfigure) {
        Rc = Hcd->Ops->DeviceConfigure(Hcd, Dev);
        if (Rc != SUCCESS)
            StdWarnPrintf("usb: DeviceConfigure failed (%d)\n", Rc);
    }

    Dev->Enumerated = TRUE;
    StdOutPrintf("usb: %u %04x:%04x %s %s [%u cfg]\n",
                 Dev->DevNum, Dev->Descriptor.idVendor,
                 Dev->Descriptor.idProduct,
                 Dev->Product[0] ? Dev->Product : "(unnamed)",
                 UsbSpeedName(Dev->Speed), Dev->NumConfigs);

    UsbProbeDrivers(Dev);
    UsbDeviceRegisterSysDev(Dev);
    return SUCCESS;
}

UsbDevice *UsbFindDevice(UINT16 Vid, UINT16 Pid) {
    ListHead *Hpos;
    ListForEach(Hpos, &GHcdList) {
        UsbHcd *Hcd = ListEntry(Hpos, UsbHcd, Node);
        ListHead *Dpos;
        ListForEach(Dpos, &Hcd->Devices) {
            UsbDevice *D = ListEntry(Dpos, UsbDevice, Node);
            if (D->Descriptor.idVendor == Vid &&
                D->Descriptor.idProduct == Pid) return D;
        }
    }
    return NULLPTR;
}

/* ==========================================================================
 * URB API
 * ======================================================================= */
Urb *UsbAllocUrb(UINT32 IsoPkts) {
    (VOID)IsoPkts;
    Urb *U = (Urb *)MemoryAllocate(sizeof(Urb));
    if (!U) return NULLPTR;
    MemSet(U, 0, sizeof(*U));
    ListInit(&U->UrbNode);
    U->State = URB_STATE_IDLE;
    return U;
}

VOID UsbFreeUrb(Urb *U) { if (U) MemoryFree(U); }

INT UsbSubmitUrb(Urb *U) {
    if (!U || !U->Dev || !U->Dev->Hcd) return INCORRECT_VALUE;
    UsbHcd *Hcd = U->Dev->Hcd;
    if (!Hcd->Ops || !Hcd->Ops->UrbEnqueue) return NOT_SUPPORTED;
    U->State = URB_STATE_SUBMITTED;
    U->Active = TRUE;
    U->Unlinked = FALSE;
    U->Status = USB_STATUS_INPROGRESS;
    U->ActualLen = 0;
    return Hcd->Ops->UrbEnqueue(Hcd, U);
}

INT UsbUnlinkUrb(Urb *U) {
    if (!U) return INCORRECT_VALUE;
    if (!U->Active) return SUCCESS;
    UsbHcd *Hcd = U->Dev->Hcd;
    U->Unlinked = TRUE;
    U->State = URB_STATE_UNLINKING;
    if (Hcd->Ops && Hcd->Ops->UrbDequeue)
        return Hcd->Ops->UrbDequeue(Hcd, U);
    return SUCCESS;
}

/* ==========================================================================
 * Synchronous helpers
 * ======================================================================= */
typedef struct {
    volatile BOOL Done;
    INT Status;
} SyncCtx;

STATIC VOID SyncComplete(Urb *U) {
    SyncCtx *Ctx = (SyncCtx *)U->Context;
    Ctx->Status = U->Status;
    __sync_synchronize();
    Ctx->Done = TRUE;
}

STATIC INT UsbSyncWait(Urb *U, SyncCtx *Ctx, UINT32 TimeoutMs) {
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(TimeoutMs);
    UsbHcd *Hcd = U->Dev->Hcd;
    while (!Ctx->Done) {
        if (TimerTicks() - Start > Timeout) {
            UsbUnlinkUrb(U);
            return TIMEOUT;
        }
        if (Hcd->Ops && Hcd->Ops->Poll) Hcd->Ops->Poll(Hcd);
        TimerSleep(1);
    }
    return Ctx->Status;
}

INT UsbControlMsg(UsbDevice *Dev, UINT32 Pipe,
                  UINT8 Request, UINT8 ReqType,
                  UINT16 Value, UINT16 Index,
                  VOID *Data, UINT16 Size, UINT32 TimeoutMs) {
    if (!Dev) return INCORRECT_VALUE;
    Urb *U = UsbAllocUrb(0);
    if (!U) return NO_MEMORY;
    UsbSetupPacket Setup;
    Setup.bmRequestType = ReqType;
    Setup.bRequest = Request;
    Setup.wValue = Value;
    Setup.wIndex = Index;
    Setup.wLength = Size;
    SyncCtx Ctx = { .Done = FALSE, .Status = 0 };
    U->Dev = Dev;
    U->Pipe = Pipe;
    U->Ep = &Dev->Ep0;
    U->SetupPacket = &Setup;
    U->TransferBuffer = Data;
    U->TransferLen = Size;
    U->Complete = SyncComplete;
    U->Context = &Ctx;
    INT Rc = UsbSubmitUrb(U);
    if (Rc != SUCCESS) { UsbFreeUrb(U); return Rc; }
    Rc = UsbSyncWait(U, &Ctx, TimeoutMs);
    INT Actual = (Rc == USB_STATUS_OK) ? (INT)U->ActualLen : Rc;
    UsbFreeUrb(U);
    return Actual;
}

INT UsbBulkMsg(UsbDevice *Dev, UINT32 Pipe, VOID *Data, INT Len,
               UINT32 *ActualLen, UINT32 TimeoutMs) {
    if (!Dev || !Data || Len <= 0) return INCORRECT_VALUE;
    Urb *U = UsbAllocUrb(0);
    if (!U) return NO_MEMORY;
    SyncCtx Ctx = { .Done = FALSE, .Status = 0 };
    U->Dev = Dev;
    U->Pipe = Pipe;
    U->TransferBuffer = Data;
    U->TransferLen = (UINT32)Len;
    U->Complete = SyncComplete;
    U->Context = &Ctx;
    INT Rc = UsbSubmitUrb(U);
    if (Rc != SUCCESS) { UsbFreeUrb(U); return Rc; }
    Rc = UsbSyncWait(U, &Ctx, TimeoutMs);
    if (ActualLen) *ActualLen = U->ActualLen;
    UsbFreeUrb(U);
    return Rc;
}

INT UsbInterruptMsg(UsbDevice *Dev, UINT32 Pipe, VOID *Data, INT Len,
                    UINT32 *ActualLen, UINT32 TimeoutMs) {
    return UsbBulkMsg(Dev, Pipe, Data, Len, ActualLen, TimeoutMs);
}

INT UsbGetDescriptor(UsbDevice *Dev, UINT8 Type, UINT8 Index,
                     UINT16 LangId, VOID *Buf, UINT32 Len) {
    UINT32 Pipe = UsbCreatePipe(Dev->DevNum, 0, USB_DIR_IN,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    return UsbControlMsg(Dev, Pipe, USB_REQ_GET_DESCRIPTOR,
                         USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
                         (UINT16)((Type << 8) | Index), LangId,
                         Buf, (UINT16)Len, 1000);
}

INT UsbSetConfiguration(UsbDevice *Dev, UINT8 Config) {
    UINT32 Pipe = UsbCreatePipe(Dev->DevNum, 0, USB_DIR_OUT,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    return UsbControlMsg(Dev, Pipe, USB_REQ_SET_CONFIGURATION,
                         USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
                         Config, 0, NULLPTR, 0, 1000);
}

INT UsbClearHalt(UsbDevice *Dev, UINT8 Endpoint) {
    UINT32 Pipe = UsbCreatePipe(Dev->DevNum, 0, USB_DIR_OUT,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    return UsbControlMsg(Dev, Pipe, USB_REQ_CLEAR_FEATURE,
                         USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_ENDPOINT,
                         USB_ENDPOINT_HALT, Endpoint, NULLPTR, 0, 1000);
}
