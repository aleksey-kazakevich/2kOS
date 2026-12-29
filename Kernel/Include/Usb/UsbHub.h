#pragma once

#include <Usb/Usb.h>
#include <Types.h>

typedef struct {
    UsbDevice *Dev;
    UINT8      NumPorts;
    UINT32     PortStatus[USB_MAXCHILDREN];
    UINT64     LastPollMs;
    UINT64     LastDisconnectMs[USB_MAXCHILDREN];
    BOOL       PortStable[USB_MAXCHILDREN];
    UINT8      FailedEnumCount[USB_MAXCHILDREN];
} UsbHub;

INT  UsbHubInit(VOID);
VOID UsbHubPollAll(VOID);
INT  UsbHubGetStatus(UsbHub *Hub, UINT8 Port, UINT32 *StatusOut);
INT  UsbHubSetFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature);
INT  UsbHubClearFeature(UsbHub *Hub, UINT8 Port, UINT16 Feature);
INT  UsbHubPortReset(UsbHub *Hub, UINT8 Port);
INT  UsbHubReadDescriptor(UsbDevice *Dev, UsbHubDesc *Desc);
