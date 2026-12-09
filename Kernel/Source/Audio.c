#include <Lib/String.h>
#include <Io/StdWarn.h>
#include <Io/StdOut.h>
#include <Return.h>
#include <Audio.h>

STATIC CONST AudioBackend *GActive = NULLPTR;

INT AudioRegisterBackend(CONST AudioBackend *B) {
    if (!B) return INCORRECT_VALUE;
    if (GActive) return ALREADY_EXISTS;
    GActive = B;
    StdOutPrintf("audio: backend '%s' registered\n", B->Name);
    return SUCCESS;
}

INT AudioInit(VOID) {
    /* Called from Main.c after Ac97Init(); nothing else to do. */
    return GActive ? SUCCESS : NOT_FOUND;
}

BOOL AudioIsReady(VOID) { return GActive != NULLPTR; }

CONST CHAR *AudioGetName(VOID) { return GActive ? GActive->Name : "none"; }

INT  AudioOpen(VOID) { return GActive && GActive->Open ? GActive->Open() : NOT_READY; }
VOID AudioClose(VOID) { if (GActive && GActive->Close) GActive->Close(); }

INT AudioWrite(CONST VOID *Data, USIZE Size, USIZE *Written) {
    if (!GActive || !GActive->Write) { if (Written) *Written = 0; return NOT_READY; }
    return GActive->Write(Data, Size, Written);
}

INT AudioWriteBlocking(CONST VOID *Data, USIZE Size) {
    USIZE Done = 0;
    while (Done < Size) {
        USIZE W = 0;
        INT Rc = AudioWrite((CONST UINT8 *)Data + Done, Size - Done, &W);
        if (Rc != SUCCESS) return Rc;
        if (W == 0) return IO_ERROR;
        Done += W;
    }
    return SUCCESS;
}

UINT32 AudioGetFree(VOID) {
    return (GActive && GActive->GetFree) ? GActive->GetFree() : 0;
}
UINT64 AudioGetPosition(VOID) {
    return (GActive && GActive->GetPosition) ? GActive->GetPosition() : 0;
}
VOID AudioSetVolume(UINT32 Percent) {
    if (GActive && GActive->SetVolume) GActive->SetVolume(Percent);
}
UINT32 AudioGetVolume(VOID) {
    return (GActive && GActive->GetVolume) ? GActive->GetVolume() : 0;
}