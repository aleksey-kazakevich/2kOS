#include <Mem/Allocator.h>
#include <Usb/UsbHub.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Usb/Usb.h>
#include <Return.h>

STATIC BOOL HubIsRootHub(UsbHub *Hub) {
    return Hub->Dev && !Hub->Dev->ParentHub && Hub->Dev->Hcd;
}

INT UsbHubGetStatus(UsbHub *Hub, UINT8 Port, UINT32 *StatusOut) {
    if (HubIsRootHub(Hub)) {
        UsbHcd *Hcd = Hub->Dev->Hcd;
        if (!Hcd->Ops || !Hcd->Ops->HubControl) return NOT_SUPPORTED;
        UINT32 Buf = 0;
        INT Rc = Hcd->Ops->HubControl(Hcd, HCD_GET_PORT_STATUS,
                                      0, Port, (UINT8 *)&Buf, 4);
        if (Rc != SUCCESS) return Rc;
        if (StatusOut) *StatusOut = Buf;
        return SUCCESS;
    }
    UINT32 Pipe = UsbCreatePipe(Hub->Dev->DevNum, 0, USB_DIR_IN,
                                Hub->Dev->Speed, Hub->Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    UINT32 Buf = 0;
    INT Rc = UsbControlMsg(Hub->Dev, Pipe, USB_REQ_GET_STATUS,
                           USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_OTHER,
                           0, Port, &Buf, 4, 1000);
    if (Rc < 0) return Rc;
    if (StatusOut) *StatusOut = Buf;
    return SUCCESS;
}

INT UsbHubSetFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature) {
    if (HubIsRootHub(Hub)) {
        UsbHcd *Hcd = Hub->Dev->Hcd;
        if (!Hcd->Ops || !Hcd->Ops->HubControl) return NOT_SUPPORTED;
        return Hcd->Ops->HubControl(Hcd, HCD_SET_PORT_FEATURE,
                                    Feature, Port, NULLPTR, 0);
    }
    UINT32 Pipe = UsbCreatePipe(Hub->Dev->DevNum, 0, USB_DIR_OUT,
                                Hub->Dev->Speed, Hub->Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    return UsbControlMsg(Hub->Dev, Pipe, USB_REQ_SET_FEATURE,
                         USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_OTHER,
                         Feature, Port, NULLPTR, 0, 1000);
}

INT UsbHubClearFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature) {
    if (HubIsRootHub(Hub)) {
        UsbHcd *Hcd = Hub->Dev->Hcd;
        if (!Hcd->Ops || !Hcd->Ops->HubControl) return NOT_SUPPORTED;
        return Hcd->Ops->HubControl(Hcd, HCD_CLEAR_PORT_FEATURE,
                                    Feature, Port, NULLPTR, 0);
    }
    UINT32 Pipe = UsbCreatePipe(Hub->Dev->DevNum, 0, USB_DIR_OUT,
                                Hub->Dev->Speed, Hub->Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    return UsbControlMsg(Hub->Dev, Pipe, USB_REQ_CLEAR_FEATURE,
                         USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_OTHER,
                         Feature, Port, NULLPTR, 0, 1000);
}

INT UsbHubPortReset(UsbHub *Hub, UINT8 Port) {
    INT Rc = UsbHubSetFeature(Hub, Port, USB_PORT_FEAT_RESET);
    if (Rc != SUCCESS) return Rc;
    UINT64 Start = TimerTicks();
    UINT64 Timeout = TimerMsToTicks(1000);
    while (TimerTicks() - Start < Timeout) {
        UINT32 Status = 0;
        UsbHubGetStatus(Hub, Port, &Status);
        if (!(Status & USB_PORT_STAT_RESET) &&
            (Status & USB_PORT_STAT_ENABLE)) {
            TimerMdelay(50);
            return SUCCESS;
        }
        TimerMdelay(5);
    }
    return TIMEOUT;
}

INT UsbHubReadDescriptor(UsbDevice *Dev, UsbHubDesc *Desc) {
    UINT8 Buf[16];
    UINT32 Pipe = UsbCreatePipe(Dev->DevNum, 0, USB_DIR_IN,
                                Dev->Speed, Dev->MaxPacketSize0,
                                USB_EP_CONTROL);
    INT Rc = UsbControlMsg(Dev, Pipe, USB_REQ_GET_DESCRIPTOR,
                           USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_DEVICE,
                           (USB_DT_HUB << 8), 0, Buf, sizeof(Buf), 1000);
    if (Rc < 4) return (Rc < 0) ? Rc : IO_ERROR;
    MemCpy(Desc, Buf, sizeof(UsbHubDesc) < (USIZE)Rc
                      ? sizeof(UsbHubDesc) : (USIZE)Rc);
    return SUCCESS;
}

/* ==========================================================================
 * Polling
 * ======================================================================= */
STATIC UsbDevice *HubFindChild(UsbHub *Hub, UINT8 Port) {
    ListHead *Pos;
    ListForEach(Pos, &Hub->Dev->Hcd->Devices) {
        UsbDevice *D = ListEntry(Pos, UsbDevice, Node);
        if (D->ParentHub == Hub->Dev && D->Port == Port) {
            return D;
        }
    }
    return NULLPTR;
}

STATIC VOID HubPoll(UsbHub *Hub) {
    UINT64 NowMs = TimerTicks() / (TimerFreq() / 1000);
    
    for (UINT8 P = 1; P <= Hub->NumPorts; P++) {
        UINT32 Status = 0;
        if (UsbHubGetStatus(Hub, P, &Status) != SUCCESS) continue;
        
        UINT32 Changed = Status ^ Hub->PortStatus[P - 1];
        BOOL Connected = (Status & USB_PORT_STAT_CONNECTION) != 0;
        UsbDevice *Existing = HubFindChild(Hub, P);
        
        // Clear change bits FIRST
        if (Status & USB_PORT_STAT_C_CONNECTION)
            UsbHubClearFeature(Hub, P, USB_PORT_FEAT_C_CONNECTION);
        if (Status & USB_PORT_STAT_C_RESET)
            UsbHubClearFeature(Hub, P, USB_PORT_FEAT_C_RESET);
        if (Status & USB_PORT_STAT_C_ENABLE)
            UsbHubClearFeature(Hub, P, USB_PORT_FEAT_C_ENABLE);
        
        if (!Connected) {
            if (Existing) {
                UsbLog("usb: hub port %u disconnected\n", P);
                UsbDisconnectDevice(Existing);
            }
            Hub->LastDisconnectMs[P - 1] = NowMs;
            Hub->PortStable[P - 1] = FALSE;
            Hub->FailedEnumCount[P - 1] = 0;
            Hub->PortStatus[P - 1] = Status;
            continue;
        }
        
        if (Hub->LastDisconnectMs[P - 1] > 0) {
            UINT64 TimeSinceDisconnect = NowMs - Hub->LastDisconnectMs[P - 1];
            if (TimeSinceDisconnect < 1000) {
                continue;
            }
            Hub->LastDisconnectMs[P - 1] = 0;
        }
        
        if (Existing && !(Changed & USB_PORT_STAT_C_CONNECTION)) {
            Hub->PortStatus[P - 1] = Status;
            continue;
        }
        
        if (Existing) {
            UsbLog("usb: hub port %u reconnected\n", P);
            UsbDisconnectDevice(Existing);
            TimerMdelay(100);
        }
        
        if (Hub->FailedEnumCount[P - 1] >= 3) {
            Hub->PortStatus[P - 1] = Status;
            continue;
        }
        
        TimerMdelay(100);
        UINT32 StableStatus = 0;
        UsbHubGetStatus(Hub, P, &StableStatus);
        if (!(StableStatus & USB_PORT_STAT_CONNECTION)) {
            UsbLog("usb: hub port %u connection bounced\n", P);
            Hub->LastDisconnectMs[P - 1] = NowMs;
            Hub->PortStatus[P - 1] = StableStatus;
            continue;
        }
        
        // Reset port
        if (UsbHubPortReset(Hub, P) != SUCCESS) {
            UsbLog("usb: hub port %u reset failed\n", P);
            Hub->PortStatus[P - 1] = Status;
            continue;
        }
        
        // Clear change bits after reset
        UsbHubClearFeature(Hub, P, USB_PORT_FEAT_C_CONNECTION);
        UsbHubClearFeature(Hub, P, USB_PORT_FEAT_C_RESET);
        UsbHubClearFeature(Hub, P, USB_PORT_FEAT_C_ENABLE);
        
        UsbHubGetStatus(Hub, P, &Status);
        Hub->PortStatus[P - 1] = Status;
        
        UINT8 Speed = USB_SPEED_FULL;
        if (Status & USB_PORT_STAT_LOW_SPEED) Speed = USB_SPEED_LOW;
        else if (Status & USB_PORT_STAT_HIGH_SPEED) Speed = USB_SPEED_HIGH;
        else if (Status & USB_PORT_STAT_SUPER_SPEED) Speed = USB_SPEED_SUPER;
        
        UsbLog("usb: hub port %u connected (speed %u)\n", P, Speed);
        
        UsbDevice *NewDev = UsbAllocDev(Hub->Dev->Hcd, Hub->Dev, P, Speed);
        if (!NewDev) continue;
        
        UINTPTR F = SpinLockAcquireIrq(&Hub->Dev->Hcd->Lock);
        ListAddTail(&Hub->Dev->Hcd->Devices, &NewDev->Node);
        SpinLockReleaseIrq(&Hub->Dev->Hcd->Lock, F);
        
        if (UsbEnumerateDevice(NewDev) != SUCCESS) {
            UsbLog("usb: hub port %u enumeration failed\n", P);
            UsbFreeDev(NewDev);
            Hub->FailedEnumCount[P - 1]++;
        } else {
            Hub->PortStable[P - 1] = TRUE;
            Hub->FailedEnumCount[P - 1] = 0;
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
        Intf->Altsetting[0].Desc.bInterfaceClass != USB_CLASS_HUB)
        return NOT_SUPPORTED;

    UsbHub *Hub = (UsbHub *)MemoryAllocate(sizeof(UsbHub));
    if (!Hub) return NO_MEMORY;
    MemSet(Hub, 0, sizeof(*Hub));
    Hub->Dev = Dev;

    for (UINT8 P = 0; P < USB_MAXCHILDREN; P++) {
        Hub->LastDisconnectMs[P] = 0;
        Hub->PortStable[P] = FALSE;
        Hub->FailedEnumCount[P] = 0;
    }

    if (!Dev->ParentHub && Dev->Hcd) {
        Hub->NumPorts = Dev->Hcd->NumPorts;
    } else {
        UsbHubDesc Desc;
        if (UsbHubReadDescriptor(Dev, &Desc) == SUCCESS)
            Hub->NumPorts = Desc.bNbrPorts;
        else
            Hub->NumPorts = 2;
    }
    if (Hub->NumPorts > USB_MAXCHILDREN) Hub->NumPorts = USB_MAXCHILDREN;

    for (UINT8 P = 1; P <= Hub->NumPorts; P++)
        UsbHubSetFeature(Hub, P, USB_PORT_FEAT_POWER);
    TimerMdelay(100);

    Dev->DriverPriv = Hub;
    if (Dev->SysDev)
        SysDeviceSetPropU32(Dev->SysDev, "hub_ports", Hub->NumPorts);
    StdOutPrintf("usb: hub dev %u, %u ports\n", Dev->DevNum, Hub->NumPorts);
    HubPoll(Hub);
    return SUCCESS;
}

STATIC VOID HubDisconnect(UsbDevice *Dev, UsbInterface *Intf) {
    (VOID)Intf;
    if (Dev->DriverPriv) { MemoryFree(Dev->DriverPriv); Dev->DriverPriv = NULLPTR; }
}

STATIC UsbDriver HubDriver = {
    .Name = "hub",
    .IdTable = HubIdTable,
    .Probe = HubProbe,
    .Disconnect = HubDisconnect,
};

INT UsbHubInit(VOID) { return UsbRegisterDriver(&HubDriver); }

VOID UsbHubPollAll(VOID) {
    STATIC UINT32 ConsecutiveChanges = 0;
    STATIC UINT64 LastChangeTime = 0;
    
    UINT64 Now = TimerTicks();
    
    ListHead *Hpos;
    ListForEach(Hpos, &GHcdList) {
        UsbHcd *Hcd = ListEntry(Hpos, UsbHcd, Node);
        if (Hcd->Ops && Hcd->Ops->Poll) Hcd->Ops->Poll(Hcd);
        
        // Poll root hub devices
        ListHead *Dpos;
        ListForEach(Dpos, &Hcd->Devices) {
            UsbDevice *D = ListEntry(Dpos, UsbDevice, Node);
            if (D->Descriptor.bDeviceClass == USB_CLASS_HUB) {
                if (D->DriverPriv) {
                    HubPoll((UsbHub *)D->DriverPriv);
                } else if (D->DevNum == 0) {
                    // Root hub - handled by HCD poll
                }
            }
        }
    }
    
    UINT32 Tpm = TimerTicksPerMs();
    if (Tpm == 0) Tpm = 1;
    if ((Now - LastChangeTime) > (UINT64)2000 * Tpm) {
        ConsecutiveChanges = 0;
    }
}
