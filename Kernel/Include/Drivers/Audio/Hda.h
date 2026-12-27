#pragma once

#include <Return.h>
#include <Types.h>

#define HDA_VENDOR_INTEL   0x8086
#define HDA_VENDOR_AMD     0x1022
#define HDA_VENDOR_NVIDIA  0x10DE
#define HDA_VENDOR_VIA     0x1106
#define HDA_VENDOR_REALTEK 0x10EC
#define HDA_VENDOR_CTI     0x8086

#define HDA_CLASS_MULTIMEDIA 0x04
#define HDA_SUBCLASS_AUDIO   0x03
#define HDA_PROGIF_HDA       0x00

/* PCI class/subclass/progif */
INT HdaInit(VOID);
BOOL HdaIsReady(VOID);
INT HdaBeep(UINT32 FreqHz, UINT32 DurationMs);