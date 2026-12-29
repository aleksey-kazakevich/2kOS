#include <Usb/UsbHid.h>
#include <Types.h>

#define USB_VID_LOGITECH        0x046D
#define USB_PID_LOGITECH_B110   0xC05B
#define USB_PID_LOGITECH_B110_V1 0xC016
#define USB_VID_VIRTUALBOX  0x80EE
#define USB_PID_VBOX_TABLET 0x0021
#define USB_PID_ANY         0xFFFF

STATIC CONST HidQuirkEntry GHidQuirks[] = {
    { USB_VID_VIRTUALBOX, USB_PID_VBOX_TABLET, HID_QUIRK_ALWAYS_ABSOLUTE },
    { USB_VID_LOGITECH,   USB_PID_LOGITECH_B110,  HID_QUIRK_ALWAYS_RELATIVE },
    { USB_VID_LOGITECH,   USB_PID_LOGITECH_B110_V1, HID_QUIRK_ALWAYS_RELATIVE },
};

UINT32 HidLookupQuirks(UINT16 Vid, UINT16 Pid) {
    UINT32 Result = 0;
    for (USIZE I = 0; I < sizeof(GHidQuirks) / sizeof(GHidQuirks[0]); I++) {
        if (GHidQuirks[I].VendorId == Vid &&
            (GHidQuirks[I].ProductId == USB_PID_ANY || GHidQuirks[I].ProductId == Pid)) {
            Result |= GHidQuirks[I].Quirks;
        }
    }
    return Result;
}
