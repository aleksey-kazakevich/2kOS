#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <Usb/Usb.h>
#include <Return.h>

/* ==========================================================================
 * Globals
 * ======================================================================= */
ListHead GHcdList;
STATIC ListHead GDriverList;
STATIC SpinLock GCoreLock;
STATIC BOOL     GCoreInit = FALSE;
STATIC UINT8    GDevNumBitmap[16];  /* 128 bits: allocated device numbers */
STATIC SysDevice *GUsbBusRoot = NULLPTR;

/* ==========================================================================
 * SysDevice integration
 * ======================================================================= */

STATIC SysDevice *UsbEnsureBusRoot(VOID) {
    if (GUsbBusRoot) return GUsbBusRoot;
    SysDevice *Root = SysDeviceGetRoot();
    if (!Root) return NULLPTR;
    GUsbBusRoot = SysDeviceCreate(Root, "USB", "USB bus", SYSDEV_TYPE_BUS);
    if (GUsbBusRoot) {
        SysDeviceSetState(GUsbBusRoot, SYSDEV_STATE_ENABLED);
    }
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
    if (Dev->ParentHub && Dev->ParentHub->SysDev) {
        Parent = Dev->ParentHub->SysDev;
    } else if (Dev->Hcd && Dev->Hcd->SysDev) {
        Parent = Dev->Hcd->SysDev;
    } else {
        Parent = UsbEnsureBusRoot();
    }
    if (!Parent) return;

    CHAR Name[32];
    SnPrintf(Name, sizeof(Name), "dev%u", Dev->DevNum);

    CHAR Desc[96];
    if (Dev->Product[0] && Dev->Manufacturer[0]) {
        SnPrintf(Desc, sizeof(Desc), "%s %s (%04x:%04x)",
                 Dev->Manufacturer, Dev->Product,
                 Dev->Descriptor.idVendor, Dev->Descriptor.idProduct);
    } else if (Dev->Product[0]) {
        SnPrintf(Desc, sizeof(Desc), "%s (%04x:%04x)",
                 Dev->Product,
                 Dev->Descriptor.idVendor, Dev->Descriptor.idProduct);
    } else {
        SnPrintf(Desc, sizeof(Desc), "USB device %04x:%04x",
                 Dev->Descriptor.idVendor, Dev->Descriptor.idProduct);
    }

    SysDeviceType Type = SYSDEV_TYPE_UNKNOWN;
    if (Dev->Descriptor.bDeviceClass == USB_CLASS_HUB) {
        Type = SYSDEV_TYPE_BUS;
    } else if (Dev->Descriptor.bDeviceClass == USB_CLASS_MASS_STORAGE) {
        Type = SYSDEV_TYPE_STORAGE;
    } else if (Dev->Descriptor.bDeviceClass == USB_CLASS_HID ||
               (Dev->NumConfigs > 0 &&
                Dev->Configs[0].Interfaces[0].Altsetting[0].Desc.bInterfaceClass == USB_CLASS_HID)) {
        Type = SYSDEV_TYPE_INPUT;
    }

    Dev->SysDev = SysDeviceCreate(Parent, Name, Desc, Type);
    if (!Dev->SysDev) return;

    SysDeviceSetPropHex(Dev->SysDev, "vendor",  Dev->Descriptor.idVendor);
    SysDeviceSetPropHex(Dev->SysDev, "device",  Dev->Descriptor.idProduct);
    SysDeviceSetPropU32(Dev->SysDev, "devnum",  Dev->DevNum);
    SysDeviceSetPropU32(Dev->SysDev, "port",    Dev->Port);
    SysDeviceSetProp(Dev->SysDev, "speed", UsbSpeedName(Dev->Speed));
    SysDeviceSetPropU32(Dev->SysDev, "class",    Dev->Descriptor.bDeviceClass);
    SysDeviceSetPropU32(Dev->SysDev, "subclass", Dev->Descriptor.bDeviceSubClass);
    SysDeviceSetPropU32(Dev->SysDev, "protocol", Dev->Descriptor.bDeviceProtocol);
    SysDeviceSetPropU32(Dev->SysDev, "maxpkt0",  Dev->MaxPacketSize0);
    SysDeviceSetPropU32(Dev->SysDev, "configs",  Dev->NumConfigs);
    if (Dev->Manufacturer[0])
        SysDeviceSetProp(Dev->SysDev, "manufacturer", Dev->Manufacturer);
    if (Dev->Product[0])
        SysDeviceSetProp(Dev->SysDev, "product", Dev->Product);
    if (Dev->Serial[0])
        SysDeviceSetProp(Dev->SysDev, "serial", Dev->Serial);

    SysDeviceSetState(Dev->SysDev, SYSDEV_STATE_ENABLED);
}

STATIC VOID UsbDeviceUnregisterSysDev(UsbDevice *Dev) {
    if (!Dev || !Dev->SysDev) return;
    /* SysDeviceDestroy is recursive — children (devices behind a hub)
     * are removed automatically. */
    SysDeviceDestroy(Dev->SysDev);
    Dev->SysDev = NULLPTR;
}

/* ==========================================================================
 * DevNum allocator
 * ======================================================================= */
STATIC INT UsbAllocDevNum(VOID) {
    for (INT I = 1; I < USB_MAXDEVNUM; I++) {
        UINT32 Byte = I / 8;
        UINT32 Bit  = I % 8;
        if (!(GDevNumBitmap[Byte] & (1U << Bit))) {
            GDevNumBitmap[Byte] |= (1U << Bit);
            return I;
        }
    }
    return -1;
}

STATIC VOID UsbFreeDevNum(UINT8 Num) {
    if (Num == 0 || Num >= USB_MAXDEVNUM) return;
    UINT32 Byte = Num / 8;
    UINT32 Bit  = Num % 8;
    GDevNumBitmap[Byte] &= ~(1U << Bit);
}

/* ==========================================================================
 * Init
 * ======================================================================= */
INT UsbInit(VOID) {
    if (GCoreInit) return SUCCESS;
    ListInit(&GHcdList);
    ListInit(&GDriverList);
    SpinLockInit(&GCoreLock);
    MemSet(GDevNumBitmap, 0, sizeof(GDevNumBitmap));
    GDevNumBitmap[0] |= 1U;   /* reserve 0 */
    GCoreInit = TRUE;
    StdOutPrintf("usb: core initialized\n");
    return SUCCESS;
}

STATIC VOID UsbCreateRootHub(UsbHcd *Hcd) {
    if (!Hcd || Hcd->NumPorts == 0) return;

    UsbDevice *Rh = UsbAllocDev(Hcd, NULLPTR, 0, USB_SPEED_FULL);
    if (!Rh) return;

    Rh->Descriptor.bLength            = sizeof(UsbDeviceDesc);
    Rh->Descriptor.bDescriptorType    = USB_DT_DEVICE;
    Rh->Descriptor.bcdUSB             = 0x0200;
    Rh->Descriptor.bDeviceClass       = 0x09;   /* USB_CLASS_HUB */
    Rh->Descriptor.bDeviceSubClass    = 0;
    Rh->Descriptor.bDeviceProtocol    = 0;
    Rh->Descriptor.bMaxPacketSize0    = 64;
    Rh->Descriptor.idVendor           = 0x1D6B; /* Linux Foundation */
    Rh->Descriptor.idProduct          = 0x0001; /* root hub */
    Rh->Descriptor.bcdDevice          = 0x0100;
    Rh->Descriptor.iManufacturer      = 0;
    Rh->Descriptor.iProduct           = 0;
    Rh->Descriptor.iSerialNumber      = 0;
    Rh->Descriptor.bNumConfigurations = 1;

    Rh->MaxPacketSize0 = 64;
    Rh->Ep0.MaxPacket  = 64;

    UsbConfig *Cfg = &Rh->Configs[0];
    Cfg->Desc.bLength             = sizeof(UsbConfigDesc);
    Cfg->Desc.bDescriptorType     = USB_DT_CONFIG;
    Cfg->Desc.wTotalLength        = sizeof(UsbConfigDesc) +
                                    sizeof(UsbInterfaceDesc);
    Cfg->Desc.bNumInterfaces      = 1;
    Cfg->Desc.bConfigurationValue = 1;
    Cfg->Desc.iConfiguration      = 0;
    Cfg->Desc.bmAttributes        = 0;
    Cfg->Desc.bMaxPower           = 0;
    Cfg->NumInterfaces            = 1;

    UsbInterface *Intf = &Cfg->Interfaces[0];
    Intf->Altsetting[0].Desc.bLength          = sizeof(UsbInterfaceDesc);
    Intf->Altsetting[0].Desc.bDescriptorType  = USB_DT_INTERFACE;
    Intf->Altsetting[0].Desc.bInterfaceNumber = 0;
    Intf->Altsetting[0].Desc.bAlternateSetting = 0;
    Intf->Altsetting[0].Desc.bNumEndpoints    = 0;
    Intf->Altsetting[0].Desc.bInterfaceClass  = 0x09;  /* hub */
    Intf->Altsetting[0].Desc.bInterfaceSubClass = 0;
    Intf->Altsetting[0].Desc.bInterfaceProtocol = 0;
    Intf->Altsetting[0].Desc.iInterface       = 0;
    Intf->NumAltsetting = 1;

    Rh->NumConfigs   = 1;
    Rh->ActiveConfig = 1;

    Rh->Enumerated = TRUE;
    Rh->Configured = TRUE;

    StrnCpy(Rh->Manufacturer, "2kOS", sizeof(Rh->Manufacturer));
    SnPrintf(Rh->Product, sizeof(Rh->Product), "%s Root Hub", Hcd->Name);

    UINTPTR F = SpinLockAcquireIrq(&Hcd->Lock);
    Rh->DevNum = Hcd->NextDevNum++;
    ListAddTail(&Hcd->Devices, &Rh->Node);
    SpinLockReleaseIrq(&Hcd->Lock, F);

    StdOutPrintf("usb: root hub '%s' created (dev %u, %u ports)\n",
                 Hcd->Name, Rh->DevNum, Hcd->NumPorts);

    UsbDeviceRegisterSysDev(Rh);

    ListHead *Pos;
    ListForEach(Pos, &GDriverList) {
        UsbDriver *Drv = ListEntry(Pos, UsbDriver, Node);
        if (!Drv->Probe) continue;
        if (Drv->Probe(Rh, Intf) == SUCCESS) {
            Intf->Driver = Drv;
            StdOutPrintf("usb: driver '%s' bound to root hub %u\n",
                         Drv->Name, Rh->DevNum);
            break;
        }
    }
}

VOID UsbRegisterHcd(UsbHcd *Hcd) {
    if (!Hcd) return;
    UINTPTR F = SpinLockAcquireIrq(&GCoreLock);

    ListHead *Pos;
    ListForEach(Pos, &GHcdList) {
        UsbHcd *Existing = ListEntry(Pos, UsbHcd, Node);
        if (Existing == Hcd) {
            SpinLockReleaseIrq(&GCoreLock, F);
            StdOutPrintf("usb: HCD '%s' already registered, skipping\n",
                         Hcd->Name);
            return;
        }
    }

    ListInit(&Hcd->Devices);
    ListInit(&Hcd->Drivers);
    SpinLockInit(&Hcd->Lock);
    Hcd->NextDevNum = 1;
    ListAddTail(&GHcdList, &Hcd->Node);
    SpinLockReleaseIrq(&GCoreLock, F);
    StdOutPrintf("usb: registered HCD '%s' (%u ports)\n",
                 Hcd->Name, Hcd->NumPorts);

    SysDevice *UsbBus = UsbEnsureBusRoot();
    if (UsbBus) {
        Hcd->SysDev = SysDeviceCreate(UsbBus, Hcd->Name,
                                       "USB Host Controller",
                                       SYSDEV_TYPE_CONTROLLER);
        if (Hcd->SysDev) {
            SysDeviceSetPropU32(Hcd->SysDev, "ports", Hcd->NumPorts);
            SysDeviceSetState(Hcd->SysDev, SYSDEV_STATE_ENABLED);
        }
    }

    UsbCreateRootHub(Hcd);
}

INT UsbRegisterDriver(UsbDriver *Drv) {
    if (!Drv || !Drv->Name) RETURN(INCORRECT_VALUE);
    UINTPTR F = SpinLockAcquireIrq(&GCoreLock);
    ListAddTail(&GDriverList, &Drv->Node);
    SpinLockReleaseIrq(&GCoreLock, F);

    /* Try to bind to already-enumerated devices */
    ListHead *Hpos;
    ListForEach(Hpos, &GHcdList) {
        UsbHcd *Hcd = ListEntry(Hpos, UsbHcd, Node);
        ListHead *Dpos;
        ListForEach(Dpos, &Hcd->Devices) {
            UsbDevice *Dev = ListEntry(Dpos, UsbDevice, Node);
            if (!Dev->Enumerated) continue;
            for (INT I = 0; I < Dev->NumConfigs; I++) {
                UsbConfig *Cfg = &Dev->Configs[I];
                for (INT J = 0; J < Cfg->NumInterfaces; J++) {
                    UsbInterface *Intf = &Cfg->Interfaces[J];
                    if (Intf->Driver) continue;
                    /* Match by id table */
                    if (Drv->IdTable) {
                        for (INT K = 0; ; K++) {
                            CONST UsbDeviceId *Id = &Drv->IdTable[K];
                            if (!Id->IdVendor && !Id->IdProduct &&
                                !Id->bDeviceClass) break;
                            BOOL Match = TRUE;
                            if (Id->IdVendor &&
                                Id->IdVendor != Dev->Descriptor.idVendor) Match = FALSE;
                            if (Id->IdProduct &&
                                Id->IdProduct != Dev->Descriptor.idProduct) Match = FALSE;
                            if (Id->bDeviceClass &&
                                Id->bDeviceClass != Dev->Descriptor.bDeviceClass) Match = FALSE;
                            if (Match && Drv->Probe) {
                                if (Drv->Probe(Dev, Intf) == SUCCESS) {
                                    Intf->Driver = Drv;
                                    StdOutPrintf("usb: %s bound to %04x:%04x intf %d\n",
                                                 Drv->Name,
                                                 Dev->Descriptor.idVendor,
                                                 Dev->Descriptor.idProduct, J);
                                }
                            }
                        }
                    }
                }
            }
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
 * Device allocation
 * ======================================================================= */
UsbDevice *UsbAllocDev(UsbHcd *Hcd, UsbDevice *ParentHub,
                       UINT8 Port, UINT8 Speed) {
    if (!Hcd) return NULLPTR;
    UsbDevice *Dev = (UsbDevice*)MemoryAllocate(sizeof(UsbDevice));
    if (!Dev) return NULLPTR;
    MemSet(Dev, 0, sizeof(*Dev));
    SpinLockInit(&Dev->Lock);
    Dev->Hcd = Hcd;
    Dev->ParentHub = ParentHub;
    Dev->Port = Port;
    Dev->Speed = Speed;
    Dev->MaxPacketSize0 = 8;    /* USB minimum */
    Dev->Ep0.Type = USB_EP_CONTROL;
    Dev->Ep0.MaxPacket = 8;
    Dev->Ep0.Dev = Dev;
    ListInit(&Dev->Ep0.UrbQueue);
    SpinLockInit(&Dev->Ep0.UrbLock);
    return Dev;
}

VOID UsbFreeDev(UsbDevice *Dev) {
    if (!Dev) return;
    UsbDeviceUnregisterSysDev(Dev);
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

    UsbDeviceUnregisterSysDev(Dev);

    /* Unbind driver */
    for (INT I = 0; I < Dev->NumConfigs; I++) {
        UsbConfig *Cfg = &Dev->Configs[I];
        for (INT J = 0; J < Cfg->NumInterfaces; J++) {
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
 * String descriptor reader (UTF-16LE → ASCII/UTF-8)
 * ======================================================================= */
STATIC VOID UsbReadString(UsbDevice *Dev, UINT8 Index,
                          CHAR *Out, UINT32 Max) {
    if (!Out || Max < 2 || Index == 0) { Out[0] = '\0'; return; }
    UINT8 Buf[256];
    INT Rc = UsbGetDescriptor(Dev, USB_DT_STRING, Index, 0x0409,
                              Buf, sizeof(Buf));
    if (Rc < 2 || Buf[0] < 2) { Out[0] = '\0'; return; }
    UINT32 Len = (Buf[0] - 2) / 2;
    UINT32 K = 0;
    for (UINT32 I = 0; I < Len && K + 3 < Max; I++) {
        UINT16 C = (UINT16)Buf[2 + I*2] | ((UINT16)Buf[3 + I*2] << 8);
        if (C < 0x80) {
            Out[K++] = (CHAR)C;
        } else if (C < 0x800) {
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
 * Config descriptor parser
 * ======================================================================= */
STATIC INT UsbParseConfig(UsbDevice *Dev, UINT8 *Buf, UINT32 Len,
                          UsbConfig *Cfg) {
    if (Len < sizeof(UsbConfigDesc)) RETURN(IO_ERROR);
    MemCpy(&Cfg->Desc, Buf, sizeof(UsbConfigDesc));
    Cfg->NumInterfaces = 0;
    UINT32 Off = Cfg->Desc.bLength;
    UINT32 Total = Cfg->Desc.wTotalLength;
    if (Total > Len) Total = Len;
    UsbInterface *CurIntf = NULLPTR;
    while (Off + 2 <= Total) {
        UINT8 Type = Buf[Off + 1];
        UINT8 DescLen = Buf[Off];
        if (DescLen < 2) break;
        if (Off + DescLen > Total) break;
        if (Type == USB_DT_INTERFACE &&
            DescLen >= sizeof(UsbInterfaceDesc)) {
            if (Cfg->NumInterfaces >= USB_MAXINTERFACES) break;
            CurIntf = &Cfg->Interfaces[Cfg->NumInterfaces];
            MemSet(CurIntf, 0, sizeof(*CurIntf));
            MemCpy(&CurIntf->Altsetting[0].Desc,
                   Buf + Off, sizeof(UsbInterfaceDesc));
            CurIntf->NumAltsetting = 1;
            CurIntf->CurAltsetting = 0;
            Cfg->NumInterfaces++;
        } else if (Type == USB_DT_ENDPOINT &&
                   DescLen >= sizeof(UsbEndpointDesc) &&
                   CurIntf) {
            UsbHostIface *Hi = &CurIntf->Altsetting[CurIntf->CurAltsetting];
            if (Hi->NumEndpoints < USB_MAXENDPOINTS) {
                UsbEndpoint *Ep = &Hi->Endpoints[Hi->NumEndpoints];
                MemCpy(&Ep->Desc, Buf + Off, sizeof(UsbEndpointDesc));
                Ep->Dev = Dev;
                Ep->Type = Ep->Desc.bmAttributes & 0x03;
                Ep->MaxPacket = Ep->Desc.wMaxPacketSize & 0x7FF;
                Ep->Interval = Ep->Desc.bInterval;
                Ep->DataToggle = 0;
                ListInit(&Ep->UrbQueue);
                SpinLockInit(&Ep->UrbLock);
                Hi->NumEndpoints++;
            }
        }
        Off += DescLen;
    }
    RETURN(SUCCESS);
}

/* ==========================================================================
 * Full enumeration (Linux-style)
 * ======================================================================= */
INT UsbEnumerateDevice(UsbDevice *Dev) {
    if (!Dev || !Dev->Hcd) RETURN(INCORRECT_VALUE);
    UsbHcd *Hcd = Dev->Hcd;
    INT Rc;

    StdOutPrintf("usb: enumerating device on port %u (speed=%u)\n", 
             Dev->Port, Dev->Speed);

    /* 1. Allocate device number */
    UINTPTR F = SpinLockAcquireIrq(&Hcd->Lock);

    INT NewDevNum = UsbAllocDevNum();
    if (NewDevNum < 0) RETURN(NO_MEMORY);

    Dev->DevNum = 0;
    Dev->MaxPacketSize0 = 8;
    Dev->Ep0.MaxPacket = 8;

    SpinLockReleaseIrq(&Hcd->Lock, F);

    if (Hcd->Ops && Hcd->Ops->EndpointEnable) {
        Rc = Hcd->Ops->EndpointEnable(Hcd, &Dev->Ep0);
        if (Rc != SUCCESS) {
            StdErrPrintf("usb: dev %u: cannot open EP0 (rc=%d)\n",
                         Dev->DevNum, Rc);
            return Rc;
        }
    }

    /* 2. Read first 8 bytes of device descriptor */
    UsbDeviceDesc Partial;
    Rc = UsbGetDescriptor(Dev, USB_DT_DEVICE, 0, 0, &Partial, 8);
    if (Rc < 8) {
    	StdErrPrintf("usb: dev %u: cannot read device descriptor (rc=%d)\n",
                 Dev->DevNum, Rc);
    	return (Rc < 0) ? Rc : IO_ERROR;
    }
    Dev->MaxPacketSize0 = Partial.bMaxPacketSize0 ?
                          Partial.bMaxPacketSize0 : 8;
    Dev->Ep0.MaxPacket = Dev->MaxPacketSize0;

    StdOutPrintf("usb: dev %u: got device descriptor (maxpkt=%u)\n",
             Dev->DevNum, Dev->MaxPacketSize0);

    /* 3. SET_ADDRESS */
    Dev->DevNum = (UINT8)NewDevNum;
    TimerMdelay(100);
    Rc = UsbSetAddress(Dev, Dev->DevNum);
    if (Rc != SUCCESS) {
        StdErrPrintf("usb: SET_ADDRESS %u failed\n", Dev->DevNum);
        return Rc;
    }
    TimerMdelay(50);

    StdOutPrintf("usb: SET_ADDRESS %u success\n", Dev->DevNum);

    if (Hcd->Ops && Hcd->Ops->AddressDevice) {
    	Rc = Hcd->Ops->AddressDevice(Hcd, Dev, Dev->DevNum);
    	if (Rc != SUCCESS) {
            StdErrPrintf("usb: HCD AddressDevice(%u) failed (%d)\n",
                     Dev->DevNum, Rc);
            return Rc;
    	}
    }
    TimerMdelay(50);

    /* 4. Full device descriptor */
    Rc = UsbGetDescriptor(Dev, USB_DT_DEVICE, 0, 0,
                      &Dev->Descriptor, sizeof(Dev->Descriptor));
    if (Rc < (INT)sizeof(Dev->Descriptor)) {
    	return (Rc < 0) ? Rc : IO_ERROR;
    }

    /* 5. Strings */
    UsbReadString(Dev, Dev->Descriptor.iManufacturer,
                  Dev->Manufacturer, sizeof(Dev->Manufacturer));
    UsbReadString(Dev, Dev->Descriptor.iProduct,
                  Dev->Product, sizeof(Dev->Product));
    UsbReadString(Dev, Dev->Descriptor.iSerialNumber,
                  Dev->Serial, sizeof(Dev->Serial));

    /* 6. All configurations */
    Dev->NumConfigs = 0;
    for (UINT8 I = 0; I < Dev->Descriptor.bNumConfigurations &&
     		I < USB_MAXCONFIG; I++) {
    	UINT8 CfgBuf[512];
    	Rc = UsbGetDescriptor(Dev, USB_DT_CONFIG, I, 0,
                          CfgBuf, sizeof(CfgBuf));
    
    	/* UsbGetDescriptor returns the number of bytes read on success,
    	 * or a negative error code. We need at least a config descriptor. */
    	if (Rc < (INT)sizeof(UsbConfigDesc)) continue;  // ← ИСПРАВЛЕНО
    
    	UsbConfig *Cfg = &Dev->Configs[Dev->NumConfigs];
    	if (UsbParseConfig(Dev, CfgBuf, (UINT32)Rc, Cfg) == SUCCESS) {
            Dev->NumConfigs++;
    	}
    }

    /* 7. SET_CONFIGURATION (first config) */
    if (Dev->NumConfigs > 0) {
        Rc = UsbSetConfiguration(Dev, Dev->Configs[0].Desc.bConfigurationValue);
        if (Rc == SUCCESS) {
            Dev->ActiveConfig = Dev->Configs[0].Desc.bConfigurationValue;
            Dev->Configured = TRUE;
        } else {
            StdWarnPrintf("usb: SET_CONFIGURATION failed (%d)\n", Rc);
        }
    }

    Dev->Enumerated = TRUE;
    StdOutPrintf("usb: %u %04x:%04x %s%s%s %s [%u cfg, %u intf]\n",
                 Dev->DevNum,
                 Dev->Descriptor.idVendor, Dev->Descriptor.idProduct,
                 Dev->Manufacturer[0] ? Dev->Manufacturer : "",
                 (Dev->Manufacturer[0] && Dev->Product[0]) ? " " : "",
                 Dev->Product[0] ? Dev->Product : "(unnamed)",
                 Dev->Speed == USB_SPEED_LOW  ? "LS" :
                 Dev->Speed == USB_SPEED_FULL ? "FS" :
                 Dev->Speed == USB_SPEED_HIGH ? "HS" :
                 Dev->Speed == USB_SPEED_SUPER ? "SS" : "??",
                 Dev->NumConfigs,
                 Dev->NumConfigs > 0 ? Dev->Configs[0].NumInterfaces : 0);

    /* 8. Probe drivers */
    ListHead *Pos;
    ListForEach(Pos, &GDriverList) {
        UsbDriver *Drv = ListEntry(Pos, UsbDriver, Node);
        if (!Drv->Probe) continue;
        for (INT I = 0; I < Dev->NumConfigs; I++) {
            UsbConfig *Cfg = &Dev->Configs[I];
            for (INT J = 0; J < Cfg->NumInterfaces; J++) {
                UsbInterface *Intf = &Cfg->Interfaces[J];
                if (Intf->Driver) continue;
                /* Match by id table */
                if (Drv->IdTable) {
                    for (INT K = 0; ; K++) {
                        CONST UsbDeviceId *Id = &Drv->IdTable[K];
                        if (!Id->IdVendor && !Id->IdProduct &&
                            !Id->bDeviceClass) break;
                        BOOL Match = TRUE;
                        if (Id->IdVendor &&
                            Id->IdVendor != Dev->Descriptor.idVendor) Match = FALSE;
                        if (Id->IdProduct &&
                            Id->IdProduct != Dev->Descriptor.idProduct) Match = FALSE;
                        if (Id->bDeviceClass &&
                            Id->bDeviceClass != Intf->Altsetting[0].Desc.bInterfaceClass)
                            Match = FALSE;
                        if (Id->bDeviceSubClass &&
                            Id->bDeviceSubClass != Intf->Altsetting[0].Desc.bInterfaceSubClass)
                            Match = FALSE;
                        if (Match) {
                            if (Drv->Probe(Dev, Intf) == SUCCESS) {
                                Intf->Driver = Drv;
                                StdOutPrintf("usb: driver '%s' bound to %u intf %d\n",
                                             Drv->Name, Dev->DevNum, J);
                            }
                        }
                    }
                }
            }
        }
    }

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
 * URB
 * ======================================================================= */
Urb *UsbAllocUrb(UINT32 IsoPkts) {
    (VOID)IsoPkts;
    Urb *U = (Urb*)MemoryAllocate(sizeof(Urb));
    if (!U) return NULLPTR;
    MemSet(U, 0, sizeof(*U));
    ListInit(&U->UrbNode);
    U->State = URB_STATE_IDLE;
    return U;
}

VOID UsbFreeUrb(Urb *Urb) {
    if (!Urb) return;
    MemoryFree(Urb);
}

INT UsbSubmitUrb(Urb *Urb) {
    if (!Urb || !Urb->Dev || !Urb->Dev->Hcd) RETURN(INCORRECT_VALUE);
    UsbHcd *Hcd = Urb->Dev->Hcd;
    if (!Hcd->Ops || !Hcd->Ops->UrbEnqueue) RETURN(NOT_SUPPORTED);
    Urb->State = URB_STATE_SUBMITTED;
    Urb->Active = TRUE;
    Urb->Unlinked = FALSE;
    Urb->Status = USB_STATUS_INPROGRESS;
    Urb->ActualLen = 0;
    return Hcd->Ops->UrbEnqueue(Hcd, Urb);
}

INT UsbUnlinkUrb(Urb *Urb) {
    if (!Urb) RETURN(INCORRECT_VALUE);
    if (!Urb->Active) return SUCCESS;
    UsbHcd *Hcd = Urb->Dev->Hcd;
    Urb->Unlinked = TRUE;
    Urb->State = URB_STATE_UNLINKING;
    if (Hcd->Ops && Hcd->Ops->UrbDequeue)
        return Hcd->Ops->UrbDequeue(Hcd, Urb);
    return SUCCESS;
}

/* ==========================================================================
 * Synchronous helpers
 * ======================================================================= */
typedef struct {
    volatile BOOL Done;
    INT           Status;
} SyncCtx;

STATIC VOID SyncComplete(Urb *Urb) {
    SyncCtx *Ctx = (SyncCtx*)Urb->Context;
    Ctx->Status = Urb->Status;
    __sync_synchronize();
    Ctx->Done = TRUE;
}

INT UsbControlMsg(UsbDevice *Dev, UINT32 Pipe,
                  UINT8 Request, UINT8 ReqType,
                  UINT16 Value, UINT16 Index,
                  VOID *Data, UINT16 Size, UINT32 TimeoutMs) {
    if (!Dev) RETURN(INCORRECT_VALUE);
    Urb *U = UsbAllocUrb(0);
    if (!U) RETURN(NO_MEMORY);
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
    UINT64 Start = TimerTicks();
    UINT64 Timeout = (UINT64)TimeoutMs * TimerFreq() / 1000;
    while (!Ctx.Done) {
        if (TimerTicks() - Start > Timeout) {
            UsbUnlinkUrb(U);
            UsbFreeUrb(U);
            return TIMEOUT;
        }

        if (Dev->Hcd && Dev->Hcd->Ops && Dev->Hcd->Ops->IrqHandler) {
            Dev->Hcd->Ops->IrqHandler(Dev->Hcd);
        }

        TimerMdelay(1);
    }

    Rc = Ctx.Status;
    INT Actual = (INT)U->ActualLen;
    UsbFreeUrb(U);
    return Rc == SUCCESS ? Actual : Rc;
}

INT UsbBulkMsg(UsbDevice *Dev, UINT32 Pipe,
               VOID *Data, INT Len,
               UINT32 *ActualLen, UINT32 TimeoutMs) {
    if (!Dev || !Data || Len <= 0) RETURN(INCORRECT_VALUE);
    Urb *U = UsbAllocUrb(0);
    if (!U) RETURN(NO_MEMORY);
    SyncCtx Ctx = { .Done = FALSE, .Status = 0 };
    U->Dev = Dev;
    U->Pipe = Pipe;
    U->TransferBuffer = Data;
    U->TransferLen = (UINT32)Len;
    U->Complete = SyncComplete;
    U->Context = &Ctx;
    INT Rc = UsbSubmitUrb(U);
    if (Rc != SUCCESS) { UsbFreeUrb(U); return Rc; }
    UINT64 Start = TimerTicks();
    UINT64 Timeout = (UINT64)TimeoutMs * TimerFreq() / 1000;
    while (!Ctx.Done) {
        if (TimerTicks() - Start > Timeout) {
            UsbUnlinkUrb(U);
            UsbFreeUrb(U);
            return TIMEOUT;
        }

        if (Dev->Hcd && Dev->Hcd->Ops && Dev->Hcd->Ops->IrqHandler) {
            Dev->Hcd->Ops->IrqHandler(Dev->Hcd);
        }

        TimerMdelay(1);
    }

    if (ActualLen) *ActualLen = U->ActualLen;
    Rc = Ctx.Status;
    UsbFreeUrb(U);
    return Rc;
}

INT UsbInterruptMsg(UsbDevice *Dev, UINT32 Pipe,
                    VOID *Data, INT Len,
                    UINT32 *ActualLen, UINT32 TimeoutMs) {
    /* Same as bulk for now; real INT would use periodic scheduling */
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

INT UsbSetAddress(UsbDevice *Dev, UINT8 Addr) {
    UINT32 Pipe = UsbCreatePipe(0, 0, USB_DIR_OUT,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    INT Rc = UsbControlMsg(Dev, Pipe, USB_REQ_SET_ADDRESS,
                           USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
                           Addr, 0, NULLPTR, 0, 1000);
    return Rc;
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