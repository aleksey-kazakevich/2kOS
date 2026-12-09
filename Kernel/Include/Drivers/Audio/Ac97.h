#pragma once

#include <Return.h>
#include <Types.h>

#define AC97_VENDOR_INTEL   0x8086
#define AC97_VENDOR_ALI     0x10B9
#define AC97_VENDOR_VIA     0x1106
#define AC97_VENDOR_SIS     0x1039
#define AC97_VENDOR_NVIDIA  0x10DE
#define AC97_VENDOR_ATI     0x1002

#define AC97_CLASS_MULTIMEDIA 0x04
#define AC97_SUBCLASS_AUDIO   0x01

INT Ac97Init(VOID);
BOOL Ac97IsReady(VOID);

/* Test tone */
INT Ac97Beep(UINT32 FreqHz, UINT32 DurationMs);