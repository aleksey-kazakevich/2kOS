#include <Mem/Allocator.h>
#include <Usb/UsbHub.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <SysDevice.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Usb/Usb.h>
#include <Return.h>

/* ==========================================================================
 * Hub control helpers
 * ======================================================================= */

STATIC BOOL HubIsRootHub(UsbHub *Hub) {
    return Hub->Dev && !Hub->Dev->ParentHub && Hub->Dev->Hcd;
}

STATIC INT HubGetStatus(UsbHub *Hub, UINT8 Port, UINT32 *Status) {
    if (HubIsRootHub(Hub)) {
        UsbHcd *Hcd = Hub->Dev->Hcd;
        if (!Hcd->Ops || !Hcd->Ops->HubControl) return NOT_SUPPORTED;
        UINT32 Buf = 0;
        INT Rc = Hcd->Ops->HubControl(Hcd, HCD_GET_PORT_STATUS,
                                       0, Port, (UINT8*)&Buf, 4);
        if (Rc != SUCCESS) return Rc;
        if (Status) *Status = Buf;
        return SUCCESS;
    }
    UINT32 Pipe = UsbCreatePipe(Hub->Dev->DevNum, 0, USB_DIR_IN,
        Hub->Dev->Speed, Hub->Dev->MaxPacketSize0, USB_EP_CONTROL);
    UINT32 Buf = 0;
    INT Rc = UsbControlMsg(Hub->Dev, Pipe, USB_REQ_GET_STATUS,
        USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_OTHER,
        0, Port, &Buf, 4, 1000);
    if (Rc < 0) return Rc;
    if (Status) *Status = Buf;
    return SUCCESS;
}

STATIC INT HubSetFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature) {
    if (HubIsRootHub(Hub)) {
        UsbHcd *Hcd = Hub->Dev->Hcd;
        if (!Hcd->Ops || !Hcd->Ops->HubControl) return NOT_SUPPORTED;
        return Hcd->Ops->HubControl(Hcd, HCD_SET_PORT_FEATURE,
                                     Feature, Port, NULLPTR, 0);
    }
    UINT32 Pipe = UsbCreatePipe(Hub->Dev->DevNum, 0, USB_DIR_OUT,
        Hub->Dev->Speed, Hub->Dev->MaxPacketSize0, USB_EP_CONTROL);
    return UsbControlMsg(Hub->Dev, Pipe, USB_REQ_SET_FEATURE,
        USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_OTHER,
        Feature, Port, NULLPTR, 0, 1000);
}

STATIC INT HubClearFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature) {
    if (HubIsRootHub(Hub)) {
        UsbHcd *Hcd = Hub->Dev->Hcd;
        if (!Hcd->Ops || !Hcd->Ops->HubControl) return NOT_SUPPORTED;
        return Hcd->Ops->HubControl(Hcd, HCD_CLEAR_PORT_FEATURE,
                                     Feature, Port, NULLPTR, 0);
    }
    UINT32 Pipe = UsbCreatePipe(Hub->Dev->DevNum, 0, USB_DIR_OUT,
        Hub->Dev->Speed, Hub->Dev->MaxPacketSize0, USB_EP_CONTROL);
    return UsbControlMsg(Hub->Dev, Pipe, USB_REQ_CLEAR_FEATURE,
        USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_OTHER,
        Feature, Port, NULLPTR, 0, 1000);
}

STATIC INT HubPortReset(UsbHub *Hub, UINT8 Port) {
    INT Rc = HubSetFeature(Hub, Port, USB_PORT_FEAT_RESET);
    if (Rc != SUCCESS) return Rc;
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(500);
    while (TimerTicks() - Start < Timeout) {
        UINT32 Status = 0;
        HubGetStatus(Hub, Port, &Status);
        if (!(Status & USB_PORT_STAT_RESET)) {
            if (Status & USB_PORT_STAT_ENABLE) {
		TimerMdelay(100);
		return SUCCESS;
	    }
        }
        TimerMdelay(5);
    }
    return TIMEOUT;
}

/* ==========================================================================
 * Hub polling
 * ======================================================================= */
STATIC VOID HubPoll(UsbHub *Hub) {
    for (UINT8 P = 1; P <= Hub->NumPorts; P++) {
        UINT32 Status = 0;
        if (HubGetStatus(Hub, P, &Status) != SUCCESS) continue;
        
        UINT32 Changed = Status ^ Hub->PortStatus[P - 1];
        if (!Changed) continue;
        
        Hub->PortStatus[P - 1] = Status;
        
        if (Status & USB_PORT_STAT_C_CONNECTION) {
            HubClearFeature(Hub, P, USB_PORT_FEAT_C_CONNECTION);
        }
        
        BOOL Connected = (Status & USB_PORT_STAT_CONNECTION) != 0;
        if (!Connected) {
            ListHead *Pos;
            ListForEach(Pos, &Hub->Dev->Hcd->Devices) {
                UsbDevice *D = ListEntry(Pos, UsbDevice, Node);
                if (D->ParentHub == Hub->Dev && D->Port == P) {
                    StdOutPrintf("usb: hub port %u: device disconnected\n", P);
                    UsbDisconnectDevice(D);
                    break;
                }
            }
            continue;
        }
        
        /* New device connected */
        TimerMdelay(100);
        if (HubPortReset(Hub, P) != SUCCESS) {
            StdErrPrintf("usb: hub port %u: reset failed\n", P);
            continue;
        }
	TimerMdelay(20);
        HubGetStatus(Hub, P, &Status);
        UINT8 Speed = USB_SPEED_FULL;
        if (Status & USB_PORT_STAT_LOW_SPEED)  Speed = USB_SPEED_LOW;
        if (Status & USB_PORT_STAT_HIGH_SPEED) Speed = USB_SPEED_HIGH;
        
        StdOutPrintf("usb: hub port %u: device connected (speed=%u)\n", P, Speed);
        
        UsbDevice *NewDev = UsbAllocDev(Hub->Dev->Hcd, Hub->Dev, P, Speed);
        if (!NewDev) continue;
        ListAddTail(&Hub->Dev->Hcd->Devices, &NewDev->Node);
        if (UsbEnumerateDevice(NewDev) != SUCCESS) {
            StdErrPrintf("usb: hub port %u: enumeration failed\n", P);
            UsbFreeDev(NewDev);
        }
    }
}

/* ==========================================================================
 * Driver binding
 * ======================================================================= */
STATIC CONST UsbDeviceId HubIdTable[] = {
    { .bDeviceClass = USB_CLASS_HUB },
    { 0, 0, 0, 0, 0 }
};

STATIC INT HubProbe(UsbDevice *Dev, UsbInterface *Intf) {
    if (Dev->Descriptor.bDeviceClass != USB_CLASS_HUB &&
        Intf->Altsetting[0].Desc.bInterfaceClass != USB_CLASS_HUB) {
        return NOT_SUPPORTED;
    }
    UsbHub *Hub = (UsbHub*)MemoryAllocate(sizeof(UsbHub));
    if (!Hub) return NO_MEMORY;
    MemSet(Hub, 0, sizeof(*Hub));
    Hub->Dev = Dev;
    
    if (!Dev->ParentHub && Dev->Hcd) {
        Hub->NumPorts = Dev->Hcd->NumPorts;
        StdOutPrintf("usb: root hub at dev %u has %u ports (from HCD)\n",
                     Dev->DevNum, Hub->NumPorts);
    } else {
        UINT8 HubDescBuf[16];
        UINT32 Pipe = UsbCreatePipe(Dev->DevNum, 0, USB_DIR_IN,
            Dev->Speed, Dev->MaxPacketSize0, USB_EP_CONTROL);
        INT Rc = UsbControlMsg(Dev, Pipe, USB_REQ_GET_DESCRIPTOR,
            USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_DEVICE,
            (USB_DT_HUB << 8), 0, HubDescBuf, sizeof(HubDescBuf), 1000);
        if (Rc >= 4) {
            Hub->NumPorts = HubDescBuf[2];
        } else {
            Hub->NumPorts = 2;
        }
    }
    if (Hub->NumPorts > USB_MAXCHILDREN) Hub->NumPorts = USB_MAXCHILDREN;
    
    /* Power on all ports */
    for (UINT8 P = 1; P <= Hub->NumPorts; P++) {
        HubSetFeature(Hub, P, USB_PORT_FEAT_POWER);
    }
    TimerMdelay(100);
    
    Dev->DriverPriv = Hub;

    if (Dev->SysDev) {
        SysDeviceSetPropU32(Dev->SysDev, "hub_ports", Hub->NumPorts);
    }

    StdOutPrintf("usb: hub at dev %u has %u ports\n",
                 Dev->DevNum, Hub->NumPorts);
    
    /* Initial scan */
    HubPoll(Hub);
    return SUCCESS;
}

STATIC VOID HubDisconnect(UsbDevice *Dev, UsbInterface *Intf) {
    (VOID)Intf;
    if (Dev->DriverPriv) MemoryFree(Dev->DriverPriv);
    Dev->DriverPriv = NULLPTR;
}

STATIC UsbDriver HubDriver = {
    .Name = "hub",
    .IdTable = HubIdTable,
    .Probe = HubProbe,
    .Disconnect = HubDisconnect,
};

INT UsbHubInit(VOID) {
    return UsbRegisterDriver(&HubDriver);
}

VOID UsbHubPollAll(VOID) {
    ListHead *Hpos;
    ListForEach(Hpos, &GHcdList) {
        UsbHcd *Hcd = ListEntry(Hpos, UsbHcd, Node);
        ListHead *Dpos;
        ListForEach(Dpos, &Hcd->Devices) {
            UsbDevice *D = ListEntry(Dpos, UsbDevice, Node);
            if (D->DriverPriv &&
                D->Descriptor.bDeviceClass == USB_CLASS_HUB) {
                HubPoll((UsbHub*)D->DriverPriv);
            }
        }
    }
}