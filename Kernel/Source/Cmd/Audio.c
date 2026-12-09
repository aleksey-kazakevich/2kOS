#include <Drivers/Audio/Ac97.h>
#include <Lib/String.h>
#include <Lib/StdIo.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Return.h>
#include <Audio.h>
#include <Cmd.h>

STATIC VOID AudioHelp(VOID) {
    StdOutPrintf("\nUsage: audio <subcommand>\n"
                 "  info              - backend, rate, volume\n"
                 "  volume <0..100>   - set volume\n"
                 "  beep [freq] [ms]  - test tone (default 1000 Hz, 200 ms)\n"
                 "\n");
}

STATIC INT CmdAudioHandler(INT ArgC, CONST CHAR *ArgV[]) {
    if (ArgC < 2) { AudioHelp(); return 0; }

    if (StrCmp(ArgV[1], "info") == 0) {
        StdOutPrintf("audio: backend=%s ready=%u\n",
                     AudioGetName(), AudioIsReady() ? 1 : 0);
        if (AudioIsReady()) {
            StdOutPrintf("  rate=%u ch=%u frame=%u\n",
                         AUDIO_RATE_HZ, AUDIO_CHANNELS, AUDIO_FRAME_SIZE);
            StdOutPrintf("  volume=%u%%\n", AudioGetVolume());
            StdOutPrintf("  free=%u position=%llu\n",
                         AudioGetFree(), AudioGetPosition());
        }
        return 0;
    }
    if (StrCmp(ArgV[1], "volume") == 0) {
        if (ArgC < 3) { StdErrPrintf("audio: volume <0..100>\n"); return -1; }
        UINT32 P = (UINT32)AToI(ArgV[2]);
        AudioSetVolume(P);
        StdOutPrintf("audio: volume=%u%%\n", AudioGetVolume());
        return 0;
    }
    if (StrCmp(ArgV[1], "beep") == 0) {
        UINT32 Freq = (ArgC >= 3) ? (UINT32)AToI(ArgV[2]) : 1000;
        UINT32 Ms   = (ArgC >= 4) ? (UINT32)AToI(ArgV[3]) : 200;
        INT Rc = Ac97Beep(Freq, Ms);
        if (Rc != SUCCESS) {
            StdErrPrintf("audio: beep failed (%d)\n", Rc);
            return -1;
        }
        return 0;
    }

    StdErrPrintf("audio: unknown subcommand '%s'\n", ArgV[1]);
    return -1;
}

INT CmdAudioRegister(VOID) {
    return CmdRegisterBuiltin("audio", "Audio control", CmdAudioHandler);
}