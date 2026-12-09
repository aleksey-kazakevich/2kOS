#include <Gui/BootScreen.h>
#include <Mem/Allocator.h>
#include <Gui/2kOSLogo.h>
#include <Lib/String.h>
#include <Time/Timer.h>
#include <Io/StdWarn.h>
#include <Scheduler.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <CmdLine.h>
#include <Basecon.h>
#include <Return.h>
#include <Asm/Io.h>
#include <Gdl.h>
#include <Rgb.h>

#define LOGO_W              64
#define LOGO_H              64

#define GRADIENT_HEIGHT     256
#define GRADIENT_VISIBLE    140
#define GRADIENT_COLOR      0x454545
#define ANIM_DURATION_MS    2200
#define FRAME_MS            16      /* ~60 FPS */

EXTERN(BOOL, BaseconEnabled);

STATIC UINT32 GLogoArgb[LOGO_W * LOGO_H];
STATIC BOOL   GLogoConverted = FALSE;
STATIC INT32  GLogoX, GLogoY;
STATIC INT32  GTextX, GTextY;
STATIC VOLATILE BOOL   GBootScreenActive = FALSE;
STATIC Task           *GBootScreenTask = NULLPTR;

STATIC UINT32 *GGradientBuf = NULLPTR;
STATIC UINT32  GGradientW   = 0;

STATIC VOID ConvertLogo(VOID) {
    if (GLogoConverted) return;
    for (INT I = 0; I < LOGO_W * LOGO_H; I++) {
        UINT16 Px = LogoBmp[I * 2] | ((UINT16)LogoBmp[I * 2 + 1] << 8);
        UINT8 R5 = (UINT8)((Px >> 11) & 0x1F);
        UINT8 G6 = (UINT8)((Px >> 5)  & 0x3F);
        UINT8 B5 = (UINT8)( Px        & 0x1F);
        UINT8 R  = (R5 << 3) | (R5 >> 2);
        UINT8 G  = (G6 << 2) | (G6 >> 4);
        UINT8 B  = (B5 << 3) | (B5 >> 2);
        GLogoArgb[I] = 0xFF000000u
                     | ((UINT32)R << 16)
                     | ((UINT32)G << 8)
                     |  (UINT32)B;
    }
    GLogoConverted = TRUE;
}

STATIC BOOL BootScreenShouldStop(VOID) {
    if (!GBootScreenActive) return TRUE;
    if (BaseconEnabled)     return TRUE;
    return FALSE;
}

/* ============================================================================
 * Layout
 * ========================================================================== */
STATIC VOID ComputeLayout(VOID) {
    UINT32 SW = GdlGetWidth();
    UINT32 SH = GdlGetHeight();
    if (SW == 0 || SH == 0) return;
    GLogoX = ((INT32)SW - LOGO_W) / 2;
    GLogoY = ((INT32)SH / 2) - 60;
    GTextX = ((INT32)SW - 15 * FONT_WIDTH) / 2;
    GTextY = GLogoY + LOGO_H + 14;
}

STATIC VOID DrawStatic(VOID) {
    GdlLayer *L = GdlLayerOf(0);
    if (!L) return;
    GdlClearLayer(L, 0xFF000000);
    GdlDrawBitmap(L, GLogoArgb, LOGO_W, LOGO_H, GLogoX, GLogoY);
    GdlDrawString(L, "Starting 2kOS",
                  GTextX, GTextY,
                  0xFFD0D0D0, 0xFF000000);
}

STATIC VOID BuildGradientBuffer(VOID) {
    if (GGradientBuf) return;
    UINT32 W = GdlGetWidth();
    if (W == 0) return;
    GGradientW = W;

    GGradientBuf = (UINT32*)MemoryAllocate((USIZE)W * GRADIENT_HEIGHT * sizeof(UINT32));
    if (!GGradientBuf) return;

    for (UINT32 Y = 0; Y < GRADIENT_HEIGHT; Y++) {
        UINT32 Alpha = 255 - (Y * 255) / (GRADIENT_HEIGHT - 1);
        UINT32 Px    = (Alpha << 24) | GRADIENT_COLOR;
        FastMemSet32(GGradientBuf + (USIZE)Y * W, Px, W);
    }
}

STATIC VOID DestroyGradientBuffer(VOID) {
    if (GGradientBuf) {
        MemoryFree(GGradientBuf);
        GGradientBuf = NULLPTR;
    }
    GGradientW = 0;
}

/* ============================================================================
 * Easing
 * ========================================================================== */
STATIC FLOAT EaseOutCubic(FLOAT T) {
    FLOAT F = 1.0f - T;
    return 1.0f - F * F * F;
}

STATIC VOID BootScreenAnimThread(VOID) {
    UINT32 SW = GdlGetWidth();
    UINT32 SH = GdlGetHeight();
    if (SW == 0 || SH == 0) { TaskExit(0); return; }

    BuildGradientBuffer();
    if (!GGradientBuf) { TaskExit(0); return; }

    INT32  StartY    = (INT32)SH;
    INT32  EndY      = (INT32)SH - GRADIENT_VISIBLE;
    UINT64 StartTime = TimerTicks();
    UINT32 Tpm       = TimerTicksPerMs();
    if (Tpm == 0) Tpm = 1;

    GdlLayer *L = GdlLayerOf(0);

    while (!BootScreenShouldStop()) {
        UINT64 Now       = TimerTicks();
        UINT64 ElapsedMs = (Now - StartTime) / Tpm;
        FLOAT  T         = (FLOAT)ElapsedMs / (FLOAT)ANIM_DURATION_MS;
        if (T > 1.0f) T = 1.0f;

        INT32 CurrentY = StartY + (INT32)((FLOAT)(EndY - StartY) * EaseOutCubic(T));

        if (L) {
            DrawStatic();
            GdlBlit(L, 0, CurrentY, GGradientW, GRADIENT_HEIGHT, GGradientBuf);
        }
        GdlPresent(TRUE);

        if (T >= 1.0f) {
            while (!BootScreenShouldStop()) {
                TimerSleep(100);
            }
            break;
        }
        TimerSleep(FRAME_MS);
    }

    DestroyGradientBuffer();
    TaskExit(0);
}

/* ============================================================================
 * Public API
 * ========================================================================== */
VOID BootScreenInit(VOID) {
    if (CmdLineIsFlagSet("nobootscreen") || CmdLineIsFlagSet("NOBOOTSCREEN")) return;
    if (!GdlIsInitialized()) {
        StdWarnPrintf("bootscreen: GDL not ready, skipping\n");
        return;
    }

    ConvertLogo();
    ComputeLayout();

    DrawStatic();
    GdlPresent(TRUE);

    GBootScreenActive = TRUE;
    INT Pid = TaskCreate(BootScreenAnimThread, KSTACK_SIZE, "bootscreen");
    if (Pid < 0) {
        StdWarnPrintf("bootscreen: failed to start anim thread\n");
        GBootScreenActive = FALSE;
        return;
    }
    StdOutPrintf("bootscreen: initialized\n");
}

VOID BootScreenShutdown(VOID) {
    if (CmdLineIsFlagSet("nobootscreen") || CmdLineIsFlagSet("NOBOOTSCREEN")) return;
    if (!GBootScreenActive) return;

    COMLOG("[2] BootScreenShutdown: active=%d", GBootScreenActive);

    GBootScreenActive = FALSE;

    TimerSleep(FRAME_MS * 3);
    DestroyGradientBuffer();

    GdlLayer *L = GdlLayerOf(0);
    if (L) {
        GdlClearLayer(L, 0xFF000000);
        GdlPresent(TRUE);
    }

    BaseconClear();

    StdOutPrintf("bootscreen: shutdown\n");
}