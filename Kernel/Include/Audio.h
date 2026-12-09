#pragma once

#include <Return.h>
#include <Types.h>

#define AUDIO_RATE_HZ       48000
#define AUDIO_CHANNELS      2
#define AUDIO_FRAME_SIZE    4       /* 2 channels * 2 bytes */
#define AUDIO_BLOCK_ALIGN   AUDIO_FRAME_SIZE

typedef struct AudioBackend {
    CONST CHAR *Name;
    INT  (*Open)(VOID);
    VOID (*Close)(VOID);
    INT  (*Write)(CONST VOID *Data, USIZE Size, USIZE *Written);
    UINT32 (*GetFree)(VOID);            /* how many bytes can be written */
    VOID (*SetVolume)(UINT32 Percent);  /* 0..100 */
    UINT32 (*GetVolume)(VOID);
    UINT64 (*GetPosition)(VOID);        /* bytes played since Open */
} AudioBackend;

INT  AudioInit(VOID);
BOOL AudioIsReady(VOID);
CONST CHAR *AudioGetName(VOID);

INT  AudioOpen(VOID);
VOID AudioClose(VOID);

INT  AudioWrite(CONST VOID *Data, USIZE Size, USIZE *Written);
INT  AudioWriteBlocking(CONST VOID *Data, USIZE Size);

UINT32 AudioGetFree(VOID);
UINT64 AudioGetPosition(VOID);

VOID AudioSetVolume(UINT32 Percent);
UINT32 AudioGetVolume(VOID);

INT AudioRegisterBackend(CONST AudioBackend *B);