#include <Drivers/Ps2/Ps2Keyboard.h>
#include <Gui/ConsoleSelection.h>
#include <Mem/Allocator.h>
#include <Io/StdWarn.h>
#include <Time/Timer.h>
#include <Lib/String.h>
#include <Lib/StdArg.h>
#include <FontAccess.h>
#include <Lib/StdIo.h>
#include <Scheduler.h>
#include <Clipboard.h>
#include <Io/StdIo.h>
#include <SpinLock.h>
#include <Basecon.h>
#include <Return.h>
#include <Asm/Io.h>
#include <Rgb.h>
#include <Gdl.h>

BOOL BaseconEnabled = FALSE;
Basecon GBasecon = {0};

STATIC BaseconInputCallback GInputCallback = NULLPTR;
STATIC VOID *GInputCallbackUserData = NULLPTR;
STATIC BOOL GBaseconSubscribed = FALSE;
STATIC VOLATILE BOOL GRunning = TRUE;
STATIC BOOL GConsoleThreadsStarted = FALSE;
STATIC Task *GConsoleTask = NULLPTR;      /* input thread  */
Task *GConsoleOutTask = NULLPTR;   /* output/present thread */
STATIC KObj *GConsoleOutObj = NULLPTR;    /* \Kernel\Consoles\Basecon */
STATIC VOLATILE BOOL GReadLineMode = FALSE;
STATIC VOLATILE BOOL GReadLineDone = FALSE;
STATIC Task         *GReadLineTask = NULLPTR;

extern VOID VfsUpdateCurrentPath(VOID);

/* ============================================================================
 * Key queue (input IRQ -> kconsole)
 * ========================================================================== */

STATIC struct {
    BaseconKeyEvent Events[BASECON_KEY_QUEUE_SIZE];
    VOLATILE UINT32 Head;
    VOLATILE UINT32 Tail;
    VOLATILE BOOL Blocked;
    SpinLock Lock;
} GKeyQueue = {0};

/* ============================================================================
 * Present flag (anyone -> kconsoleout)
 *
 * BaseconProcessKey / kconsoleout / kcursorblink mark "please present
 * at the next 16 ms tick". kconsoleout is the only thread that calls
 * GdlPresent. The flag is best-effort: a missed set is harmless, the
 * next draw will set it again.
 * ========================================================================== */

STATIC VOLATILE BOOL GNeedPresent = FALSE;

STATIC VOID BaseconRequestPresent(VOID) {
    GNeedPresent = TRUE;
    if (GConsoleOutTask) TaskWakeup(GConsoleOutTask);
}

STATIC VOID KeyboardHandler(KeyEvent *Event, VOID *UserData);

/* ============================================================================
 * GDL draw wrappers
 *
 * These do NOT take GBasecon.Lock. GBasecon.Lock is held only while
 * mutating Screen[][] / Input.*, and the draw calls are made outside
 * it. GdlDrawChar itself is safe from any context (it takes a short
 * L->DirtyLock inside).
 *
 * Cells are drawn at (X*FONT_WIDTH, Y*FONT_LINE_HEIGHT).
 * ========================================================================== */

STATIC INLINE GdlLayer *BaseconLayer(VOID) { return GdlLayerOf(0); }

STATIC INLINE VOID BaseconFillCell(INT32 X, INT32 Y, FramebufferColor C) {
    GdlLayer *L = BaseconLayer();
    if (L) GdlFillRect(L, X, Y, FONT_WIDTH, FONT_LINE_HEIGHT, GDL_COLOR(C));
}

STATIC INLINE VOID BaseconDrawCell(CHAR Ch, UINT32 X, UINT32 Y,
                                    FramebufferColor Fg, FramebufferColor Bg) {
    /* Invert fg/bg if this cell is part of a console selection. */
    if (ConsoleSelectionCovers(X, Y)) {
        FramebufferColor T = Fg; Fg = Bg; Bg = T;
    }
    GdlLayer *L = BaseconLayer();
    if (L) {
        GdlDrawChar(L, Ch,
                    (INT32)(X * FONT_WIDTH),
                    (INT32)(Y * FONT_LINE_HEIGHT),
                    GDL_COLOR(Fg), GDL_COLOR(Bg));
    }
}

STATIC INLINE VOID BaseconDrawStringAt(CONST CHAR *S, UINT32 X, UINT32 Y,
                                        FramebufferColor Fg,
                                        FramebufferColor Bg) {
    GdlLayer *L = BaseconLayer();
    if (L) {
        GdlDrawString(L, S,
                      (INT32)(X * FONT_WIDTH),
                      (INT32)(Y * FONT_LINE_HEIGHT),
                      GDL_COLOR(Fg), GDL_COLOR(Bg));
    }
}

STATIC INLINE VOID BaseconClearScreen(FramebufferColor Bg) {
    GdlLayer *L = BaseconLayer();
    if (L) GdlFillRect(L, 0, 0, GdlGetWidth(), GdlGetHeight(), GDL_COLOR(Bg));
}

/* ============================================================================
 * Virtual screen — called under GBasecon.Lock only
 * ========================================================================== */

STATIC VOID BaseconPutCellLocked(UINT32 X, UINT32 Y, CHAR Ch,
                                  FramebufferColor Fg, FramebufferColor Bg) {
    if (X >= GBasecon.Width || Y >= GBasecon.Height) return;

    BaseconCell *Cell = &GBasecon.Screen[Y][X];
    Cell->Ch = Ch;
    Cell->Fg = Fg;
    Cell->Bg = Bg;

    /* Draw the cell outside the lock. The lock is released before
     * this call in BaseconProcessKey; but we also use this from
     * console output, where the lock is short. */
    BaseconDrawCell(Ch, X, Y, Fg, Bg);
}

STATIC VOID BaseconClearCellLocked(UINT32 X, UINT32 Y) {
    BaseconPutCellLocked(X, Y, ' ', GBasecon.Fg, GBasecon.Bg);
}

/* Redraw the visible prompt line from Screen[][] (or from Prompt +
 * Input.Buffer). Used when ViewStart shifts. O(width), rare. */
STATIC VOID BaseconRedrawLineFromScratchLocked(UINT32 Row) {
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 TotalLen  = PromptLen + GBasecon.Input.Length;
    UINT32 ViewStart = GBasecon.Input.ViewStart;
    UINT32 WinW      = GBasecon.Width;

    for (UINT32 X = 0; X < WinW; X++) {
        UINT32 I = ViewStart + X;
        if (I < TotalLen) {
            CHAR Ch = (I < PromptLen) ? GBasecon.Prompt[I]
                                      : GBasecon.Input.Buffer[I - PromptLen];
            BaseconPutCellLocked(X, Row, Ch, GBasecon.Fg, GBasecon.Bg);
        } else {
            BaseconClearCellLocked(X, Row);
        }
    }
}

/* Scroll the whole screen one text row up. Pixel memmove stays; this
 * is called once per 40+ lines of output, not per key. */
STATIC VOID BaseconScrollUpLocked(VOID) {
    GdlLayer *L = BaseconLayer();
    if (!L || !L->Buffer) return;

    UINT32 SW = GdlGetWidth();
    UINT32 SH = GdlGetHeight();
    UINT32 LinePixels = FONT_LINE_HEIGHT;
    if (LinePixels >= SH) return;

    UINT32 Stride = L->Mode.Pitch / 4;
    if (Stride == 0) Stride = L->Mode.Width;

    UINT8 *Base = (UINT8 *)L->Buffer;
    UINT64 SrcOff  = (UINT64)LinePixels * Stride * 4;
    UINT64 DstOff  = 0;
    UINT64 MoveLen = (UINT64)(SH - LinePixels) * Stride * 4;
    MemMove(Base + DstOff, Base + SrcOff, (USIZE)MoveLen);

    UINT32 BgPx = GDL_COLOR(GBasecon.Bg);
    UINT32 *LastRow = L->Buffer + (UINT64)(SH - LinePixels) * Stride;
    FastMemSet32(LastRow, BgPx, SW * LinePixels);

    for (UINT32 Y = 0; Y + 1 < GBasecon.Height; Y++)
        MemCpy(&GBasecon.Screen[Y][0], &GBasecon.Screen[Y + 1][0],
               sizeof(BaseconCell) * GBasecon.Width);
    for (UINT32 X = 0; X < GBasecon.Width; X++) {
        GBasecon.Screen[GBasecon.Height - 1][X].Ch = ' ';
        GBasecon.Screen[GBasecon.Height - 1][X].Fg = GBasecon.Fg;
        GBasecon.Screen[GBasecon.Height - 1][X].Bg = GBasecon.Bg;
    }
    GdlMarkFullDirty(L);
}

STATIC VOID BaseconNewlineLocked(VOID) {
    GBasecon.CursorX = 0;
    if (GBasecon.CursorY + 1 < GBasecon.Height) {
        GBasecon.CursorY++;
    } else {
        BaseconScrollUpLocked();
    }
}

STATIC VOID BaseconEnsureCursorLocked(VOID) {
    if (GBasecon.CursorX >= GBasecon.Width) {
        BaseconNewlineLocked();
    }
}

/* ============================================================================
 * Character output (console output path)
 *
 * These functions run from kconsoleout, with GBasecon.Lock held only
 * for the Screen[][]/Cursor update. The Gdl draw happens inside the
 * lock but is O(1) (one cell), so the lock hold time is bounded by a
 * single GdlDrawChar (which itself only takes L->DirtyLock briefly).
 * ========================================================================== */

STATIC VOID BaseconEraseCellLocked(UINT32 X, UINT32 Y) {
    if (X >= GBasecon.Width || Y >= GBasecon.Height) return;
    BaseconCell *C = &GBasecon.Screen[Y][X];
    C->Ch = ' ';
    C->Fg = GBasecon.Fg;
    C->Bg = GBasecon.Bg;
    BaseconDrawCell(' ', X, Y, C->Fg, C->Bg);
}

STATIC VOID BaseconEraseInLineLocked(UINT32 Mode) {
    UINT32 Y = GBasecon.CursorY;
    if (Y >= GBasecon.Height) return;
    UINT32 X0, X1;
    switch (Mode) {
        case 0:  X0 = GBasecon.CursorX; X1 = GBasecon.Width; break;
        case 1:  X0 = 0;                X1 = GBasecon.CursorX + 1; break;
        case 2:  X0 = 0;                X1 = GBasecon.Width; break;
        default: return;
    }
    if (X0 >= GBasecon.Width) return;
    if (X1 > GBasecon.Width) X1 = GBasecon.Width;
    for (UINT32 X = X0; X < X1; X++) {
        BaseconEraseCellLocked(X, Y);
    }
}

STATIC VOID BaseconEraseInDisplayLocked(UINT32 Mode) {
    UINT32 Cy = GBasecon.CursorY;
    UINT32 Cx = GBasecon.CursorX;

    switch (Mode) {
        case 0:
            /* From cursor to end of screen. */
            BaseconEraseInLineLocked(0);
            for (UINT32 Y = Cy + 1; Y < GBasecon.Height; Y++) {
                for (UINT32 X = 0; X < GBasecon.Width; X++) {
                    BaseconEraseCellLocked(X, Y);
                }
            }
            break;

        case 1:
            /* From start to cursor. */
            for (UINT32 Y = 0; Y < Cy; Y++) {
                for (UINT32 X = 0; X < GBasecon.Width; X++) {
                    BaseconEraseCellLocked(X, Y);
                }
            }
            BaseconEraseInLineLocked(1);
            break;

        case 2:
            /* Whole screen. */
            for (UINT32 Y = 0; Y < GBasecon.Height; Y++) {
                for (UINT32 X = 0; X < GBasecon.Width; X++) {
                    BaseconEraseCellLocked(X, Y);
                }
            }
            break;

        default:
            break;
    }
}

STATIC VOID BaseconCursorSetLocked(UINT32 Row, UINT32 Col) {
    /* ANSI is 1-based. Clamp. */
    if (Row < 1) Row = 1;
    if (Col < 1) Col = 1;
    if (Row > GBasecon.Height) Row = GBasecon.Height;
    if (Col > GBasecon.Width)  Col = GBasecon.Width;

    GBasecon.CursorY = Row - 1;
    GBasecon.CursorX = Col - 1;
}

STATIC VOID BaseconCursorMoveLocked(INT32 DX, INT32 DY) {
    INT32 X = (INT32)GBasecon.CursorX + DX;
    INT32 Y = (INT32)GBasecon.CursorY + DY;
    if (X < 0) X = 0;
    if (Y < 0) Y = 0;
    if (X >= (INT32)GBasecon.Width)  X = (INT32)GBasecon.Width  - 1;
    if (Y >= (INT32)GBasecon.Height) Y = (INT32)GBasecon.Height - 1;
    GBasecon.CursorX = (UINT32)X;
    GBasecon.CursorY = (UINT32)Y;
}

/* SGR: minimal colour support. Maps ANSI 30-37 / 40-47 / 1 /
 * 0 / 39 / 49 to the named RGB palette. */
STATIC VOID BaseconApplySgrLocked(UINT8 *Params, UINT8 Count) {
    static CONST FramebufferColor Palette[8] = {
        {0,   0,   0,   255},   /* 30 black   */
        {170, 0,   0,   255},   /* 31 red     */
        {0,   170, 0,   255},   /* 32 green   */
        {170, 85,  0,   255},   /* 33 yellow  */
        {0,   0,   170, 255},   /* 34 blue    */
        {170, 0,   170, 255},   /* 35 magenta */
        {0,   170, 170, 255},   /* 36 cyan    */
        {170, 170, 170, 255},   /* 37 white   */
    };
    static CONST FramebufferColor Bright[8] = {
        {85,  85,  85,  255},
        {255, 85,  85,  255},
        {85,  255, 85,  255},
        {255, 255, 85,  255},
        {85,  85,  255, 255},
        {255, 85,  255, 255},
        {85,  255, 255, 255},
        {255, 255, 255, 255},
    };

    FramebufferColor DefaultFg = RGB_TO_COLOR(RGB_GRAY);
    FramebufferColor DefaultBg = RGB_TO_COLOR(RGB_BLACK);

    if (Count == 0) {
        /* ESC[m == ESC[0m */
        GBasecon.Fg = DefaultFg;
        GBasecon.Bg = DefaultBg;
        return;
    }

    for (UINT8 I = 0; I < Count; I++) {
        UINT8 P = Params[I];
        if (P == 0) {
            GBasecon.Fg = DefaultFg;
            GBasecon.Bg = DefaultBg;
        } else if (P == 1) {
            /* Bright. Applies to subsequent 30-37. We cannot
             * easily remap already-set colours, so set a flag by
             * using the bright palette for the next fg/bg.
             * Simplified: just remember Bright was requested. */
            /* Marker: shift fg by +8; Palette[I+8] in the next if. */
            GBasecon.Fg = Bright[(GBasecon.Fg.R > 128) ? 7 : 0];
        } else if (P >= 30 && P <= 37) {
            GBasecon.Fg = Palette[P - 30];
        } else if (P == 39) {
            GBasecon.Fg = DefaultFg;
        } else if (P >= 40 && P <= 47) {
            GBasecon.Bg = Palette[P - 40];
        } else if (P == 49) {
            GBasecon.Bg = DefaultBg;
        } else if (P == 7) {
            FramebufferColor T = GBasecon.Fg;
            GBasecon.Fg = GBasecon.Bg;
            GBasecon.Bg = T;
        } else {
            /* Unsupported SGR; ignore. */
        }
    }
}

STATIC VOID BaseconAnsiDispatchLocked(UINT8 Final) {
    UINT8 P0 = (GBasecon.AnsiParamCount > 0) ? GBasecon.AnsiParams[0] : 0;
    UINT8 P1 = (GBasecon.AnsiParamCount > 1) ? GBasecon.AnsiParams[1] : 0;

    switch (Final) {
    case 'H':
    case 'f':
        BaseconCursorSetLocked(P0 ? P0 : 1, P1 ? P1 : 1);
        break;

    case 'A':
        BaseconCursorMoveLocked(0, -(INT32)(P0 ? P0 : 1));
        break;
    case 'B':
        BaseconCursorMoveLocked(0, (INT32)(P0 ? P0 : 1));
        break;
    case 'C':
        BaseconCursorMoveLocked((INT32)(P0 ? P0 : 1), 0);
        break;
    case 'D':
        BaseconCursorMoveLocked(-(INT32)(P0 ? P0 : 1), 0);
        break;

    case 'G':
        BaseconCursorSetLocked(GBasecon.CursorY + 1, P0 ? P0 : 1);
        break;
    case 'd':
        BaseconCursorSetLocked(P0 ? P0 : 1, GBasecon.CursorX + 1);
        break;

    case 'J':
        BaseconEraseInDisplayLocked(P0);
        break;
    case 'K':
        BaseconEraseInLineLocked(P0);
        break;

    case 'm':
        BaseconApplySgrLocked(GBasecon.AnsiParams, GBasecon.AnsiParamCount);
        break;

    case 'h':
    case 'l': {
        if (GBasecon.AnsiPriv == '?' && GBasecon.AnsiParamCount >= 1) {
            if (P0 == 25) {
                GBasecon.CursorVisible = (Final == 'h');
            }
        }
        break;
    }

    default:
        /* Unknown final byte: ignore. */
        break;
    }
}

STATIC VOID BaseconPutCharLocked(CHAR C) {
    if (!GBasecon.Initialized || !BaseconEnabled) return;

    UINT8 U = (UINT8)C;

    /* -------- ANSI state machine -------- */
    switch (GBasecon.AnsiState) {
    case 0: /* normal */
        if (U == 0x1B) {
            GBasecon.AnsiState = 1;
            return;
        }
        break;

    case 1: /* ESC */
        if (U == '[') {
            GBasecon.AnsiState = 2;
            GBasecon.AnsiPriv = 0;
            GBasecon.AnsiParamCount = 0;
            GBasecon.AnsiParamCur = 0;
            GBasecon.AnsiParamValid = FALSE;
            return;
        }
        if (U == '7') {           /* save cursor */
            GBasecon.SavedCursorX = GBasecon.CursorX;
            GBasecon.SavedCursorY = GBasecon.CursorY;
            GBasecon.AnsiState = 0;
            return;
        }
        if (U == '8') {           /* restore cursor */
            GBasecon.CursorX = GBasecon.SavedCursorX;
            GBasecon.CursorY = GBasecon.SavedCursorY;
            GBasecon.AnsiState = 0;
            return;
        }
        /* Unknown ESC x: consume and return to normal. */
        GBasecon.AnsiState = 0;
        return;

    case 2: /* CSI: either '?' for private, digits, ';', or final byte */
        if (U == '?') {
            GBasecon.AnsiPriv = '?';
            return;
        }
        if (U >= '0' && U <= '9') {
            if (GBasecon.AnsiParamCount < 8) {
                UINT32 V = (UINT32)GBasecon.AnsiParamCur * 10 + (U - '0');
                if (V > 255) V = 255;
                GBasecon.AnsiParamCur = (UINT8)V;
                GBasecon.AnsiParamValid = TRUE;
            }
            return;
        }
        if (U == ';') {
            if (GBasecon.AnsiParamCount < 8) {
                GBasecon.AnsiParams[GBasecon.AnsiParamCount++] =
                    GBasecon.AnsiParamValid ? GBasecon.AnsiParamCur : 0;
            }
            GBasecon.AnsiParamCur = 0;
            GBasecon.AnsiParamValid = FALSE;
            return;
        }
        /* Final byte: 0x40..0x7E. Flush current param. */
        if (U >= 0x40 && U <= 0x7E) {
            if (GBasecon.AnsiParamCount < 8) {
                GBasecon.AnsiParams[GBasecon.AnsiParamCount++] =
                    GBasecon.AnsiParamValid ? GBasecon.AnsiParamCur : 0;
            }
            BaseconAnsiDispatchLocked(U);
            GBasecon.AnsiState = 0;
            return;
        }
        /* Invalid byte in CSI: consume and reset. */
        GBasecon.AnsiState = 0;
        return;
    }

    /* -------- regular character handling (old code) -------- */
    if (C == '\r') { GBasecon.CursorX = 0; return; }
    if (C == '\n') { BaseconNewlineLocked(); return; }
    if (C == '\b') {
        if (GBasecon.CursorX > 0) {
            GBasecon.CursorX--;
        } else if (GBasecon.CursorY > 0) {
            GBasecon.CursorY--;
            GBasecon.CursorX = GBasecon.Width - 1;
        }
        return;
    }
    if (C == '\t') {
        UINT32 Next = (GBasecon.CursorX + 8) & ~7u;
        if (Next >= GBasecon.Width) Next = GBasecon.Width - 1;
        UINT32 SaveX = GBasecon.CursorX;
        GBasecon.CursorX = Next;
        while (SaveX < GBasecon.CursorX && SaveX < GBasecon.Width) {
            BaseconClearCellLocked(SaveX, GBasecon.CursorY);
            SaveX++;
        }
        return;
    }

    if (U < 0x20) return;

    BaseconEnsureCursorLocked();
    BaseconPutCellLocked(GBasecon.CursorX, GBasecon.CursorY,
                         C, GBasecon.Fg, GBasecon.Bg);
    GBasecon.CursorX++;
}

STATIC VOID BaseconPutStringLocked(CONST CHAR *Str) {
    if (!GBasecon.Initialized || !Str || !BaseconEnabled) return;
    while (*Str) BaseconPutCharLocked(*Str++);
}

STATIC VOID BaseconRedrawFullLocked(VOID) {
    if (!GBasecon.Initialized || !BaseconEnabled) return;

    BaseconClearScreen(GBasecon.Bg);

    for (UINT32 Y = 0; Y < GBasecon.Height; Y++) {
        for (UINT32 X = 0; X < GBasecon.Width; X++) {
            BaseconCell *Cell = &GBasecon.Screen[Y][X];
            CHAR Ch = Cell->Ch ? Cell->Ch : ' ';
            BaseconDrawCell(Ch, X, Y, Cell->Fg, Cell->Bg);
        }
    }

    /* Draw cursor on top. */
    if (GBasecon.CursorVisible && !GBasecon.PromptPending &&
	GBasecon.Input.PromptRow != BASECON_PROMPT_ROW_INVALID &&
        GBasecon.CursorX < GBasecon.Width &&
        GBasecon.CursorY < GBasecon.Height) {
        BaseconCell *C = &GBasecon.Screen[GBasecon.CursorY][GBasecon.CursorX];
        CHAR Ch = C->Ch ? C->Ch : ' ';
        BaseconDrawCell(Ch, GBasecon.CursorX, GBasecon.CursorY,
                        C->Bg, C->Fg);
    }

    BaseconRequestPresent();
}

VOID BaseconRedrawFull(VOID) {
    if (!GBasecon.Initialized) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
    BaseconRedrawFullLocked();
    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    BaseconRequestPresent();
}

/* ============================================================================
 * Key queue push
 * ========================================================================== */

VOID BaseconQueueKey(UINT8 ScanCode, CHAR Ascii, UINT8 Modifiers, BOOL Pressed) {
    UINTPTR Flags = SpinLockAcquireIrq(&GKeyQueue.Lock);

    UINT32 Next = (GKeyQueue.Head + 1) % BASECON_KEY_QUEUE_SIZE;
    if (Next == GKeyQueue.Tail) {
        SpinLockReleaseIrq(&GKeyQueue.Lock, Flags);
        return;
    }

    GKeyQueue.Events[GKeyQueue.Head].ScanCode  = ScanCode;
    GKeyQueue.Events[GKeyQueue.Head].Ascii     = Ascii;
    GKeyQueue.Events[GKeyQueue.Head].Modifiers = Modifiers;
    GKeyQueue.Events[GKeyQueue.Head].Pressed   = Pressed;
    GKeyQueue.Head = Next;

    BOOL NeedWake = GKeyQueue.Blocked;
    GKeyQueue.Blocked = FALSE;

    Task *ReadTask   = GReadLineMode ? GReadLineTask   : NULLPTR;
    Task *Console    = GReadLineMode ? NULLPTR          : GConsoleTask;

    SpinLockReleaseIrq(&GKeyQueue.Lock, Flags);

    if (NeedWake) {
    	if (GReadLineMode && GReadLineTask) TaskWakeup(GReadLineTask);
    	else if (GConsoleTask)              TaskWakeup(GConsoleTask);
    }
}

/* ============================================================================
 * Cursor drawing
 *
 * Inverts the cell under the cursor. Does NOT Present. Does NOT take
 * GBasecon.Lock — the caller may hold it (see ProcessKey) or not.
 * GdlDrawChar is reentrant-safe w.r.t. itself (L->DirtyLock).
 *
 * The "current" cell in Screen[][] is authoritative; the cursor is a
 * transient overlay.
 * ========================================================================== */

STATIC INLINE BOOL BaseconCursorCellIs(UINT32 X, UINT32 Y) {
    return GBasecon.InputMode &&
           X == GBasecon.CursorX &&
           Y == GBasecon.CursorY;
}

STATIC UINT32 BaseconCursorScreenX(VOID) {
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 LogicalCursor = PromptLen + GBasecon.Input.CursorPos;
    if (LogicalCursor < GBasecon.Input.ViewStart) return 0;
    return LogicalCursor - GBasecon.Input.ViewStart;
}

STATIC UINT32 BaseconCursorScreenY(VOID) {
    return GBasecon.Input.PromptRow;
}

STATIC VOID BaseconEraseCursor(VOID) {
    if (!GBasecon.Initialized || !GBasecon.InputMode) return;
    if (GBasecon.Input.PromptRow == BASECON_PROMPT_ROW_INVALID) return;
    if (GBasecon.PromptPending) return;
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 LogicalCursor = PromptLen + GBasecon.Input.CursorPos;
    UINT32 ViewStart = GBasecon.Input.ViewStart;
    UINT32 WinW      = GBasecon.Width;
    UINT32 FirstRow  = GBasecon.Input.PromptRow;

    if (LogicalCursor < ViewStart) return;

    UINT32 Offset = LogicalCursor - ViewStart;
    UINT32 R = Offset / WinW;
    UINT32 X = Offset % WinW;
    UINT32 Y = FirstRow + R;
    if (Y >= GBasecon.Height) return;

    BaseconCell *Cell = &GBasecon.Screen[Y][X];
    CHAR Ch = Cell->Ch ? Cell->Ch : ' ';
    BaseconDrawCell(Ch, X, Y, Cell->Fg, Cell->Bg);
}

STATIC VOID BaseconDrawCursor(BOOL On) {
    if (!GBasecon.Initialized || !GBasecon.InputMode) return;
    if (GBasecon.Input.PromptRow == BASECON_PROMPT_ROW_INVALID) return;
    if (GBasecon.PromptPending) return;
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 LogicalCursor = PromptLen + GBasecon.Input.CursorPos;
    UINT32 ViewStart = GBasecon.Input.ViewStart;
    UINT32 WinW      = GBasecon.Width;
    UINT32 FirstRow  = GBasecon.Input.PromptRow;

    if (LogicalCursor < ViewStart) return;   /* not visible */

    UINT32 Offset = LogicalCursor - ViewStart;
    UINT32 R = Offset / WinW;
    UINT32 X = Offset % WinW;
    UINT32 Y = FirstRow + R;

    if (Y >= GBasecon.Height) return;
    if (X >= GBasecon.Width) return;

    BaseconCell *Cell = &GBasecon.Screen[Y][X];
    CHAR Ch = Cell->Ch ? Cell->Ch : ' ';
    BaseconDrawCell(Ch, X, Y, On ? Cell->Bg : Cell->Fg,
                             On ? Cell->Fg : Cell->Bg);
}

/* ============================================================================
 * Input redraw — O(1) for the common case
 *
 * Backspace/Delete/printable only touch 1-2 cells. We compute the
 * affected screen columns from the old and new logical positions,
 * redraw only those, and reposition the cursor.
 *
 * ViewStart shifting (when the cursor moves off the right edge or
 * the string shrinks back under it) still needs a full line redraw,
 * but that happens once per Width keypresses, not per keypress.
 * ========================================================================== */

STATIC VOID BaseconInputRecalcViewStartLocked(VOID) {
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 TotalLen  = PromptLen + GBasecon.Input.Length;
    UINT32 LogicalCursor = PromptLen + GBasecon.Input.CursorPos;
    UINT32 WinW = GBasecon.Width;

    if (LogicalCursor < GBasecon.Input.ViewStart) {
        GBasecon.Input.ViewStart = LogicalCursor;
    }
    if (LogicalCursor >= GBasecon.Input.ViewStart + WinW) {
        GBasecon.Input.ViewStart = LogicalCursor - WinW + 1;
    }
    UINT32 MaxView = (TotalLen > WinW) ? (TotalLen - WinW) : 0;
    if (GBasecon.Input.ViewStart > MaxView) {
        GBasecon.Input.ViewStart = MaxView;
    }
}

/* Redraw the entire visible line. Called only when ViewStart changed
 * or after history recall, not on every Backspace. */
STATIC VOID BaseconInputRedrawLineLocked(VOID) {
    BaseconInputRecalcViewStartLocked();
    BaseconRedrawLineFromScratchLocked(GBasecon.Input.PromptRow);
    BaseconDrawCursor(TRUE);
}

/* Erase cursor, then draw it. Cheap. */
STATIC VOID BaseconInputReassembleCursorLocked(VOID) {
    BaseconEraseCursor();
    BaseconDrawCursor(TRUE);
}

STATIC VOID BaseconSyncInputRowLocked(VOID);

/* Called by ProcessKey after the input buffer and logical cursor
 * changed. Only redraws the affected cells:
 *   - the cell the cursor left,
 *   - the cell the cursor entered,
 *   - any cells whose content changed (shift on insert/delete).
 *
 * Since the caller modifies the buffer, the simplest safe thing is:
 * redraw the character at CursorPos (or blank if past Len), and the
 * character at CursorPos-1 if Backspace, and the character at
 * CursorPos+1 if Delete. That covers all single-cell edits.
 *
 * If ViewStart moved, fall back to full line redraw.
 */
STATIC VOID BaseconInputRedrawAfterEditLocked(UINT32 OldCursorPos,
                                               UINT32 EditKind) {
    (VOID)OldCursorPos;
    (VOID)EditKind;
    BaseconInputRecalcViewStartLocked();
    BaseconSyncInputRowLocked();
    /* Redraw every row that Prompt + Input might occupy. */
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 TotalLen  = PromptLen + GBasecon.Input.Length;
    UINT32 ViewStart = GBasecon.Input.ViewStart;
    UINT32 WinW      = GBasecon.Width;
    UINT32 RowCount  = (TotalLen - ViewStart + WinW - 1) / WinW;
    if (RowCount == 0) RowCount = 1;
    UINT32 FirstRow  = GBasecon.Input.PromptRow;

    for (UINT32 R = 0; R < RowCount; R++) {
        UINT32 Y = FirstRow + R;
        if (Y >= GBasecon.Height) break;
        for (UINT32 X = 0; X < WinW; X++) {
            BaseconCell *C = &GBasecon.Screen[Y][X];
            BaseconDrawCell(C->Ch ? C->Ch : ' ', X, Y, C->Fg, C->Bg);
        }
    }
    BaseconDrawCursor(TRUE);
}

/* Sync the visible line from Prompt + Input.Buffer into Screen[][].
 * Called after any edit that changes Len/CursorPos. */
STATIC VOID BaseconSyncInputRowLocked(VOID) {
    UINT32 PromptLen = (UINT32)StrLen(GBasecon.Prompt);
    UINT32 TotalLen  = PromptLen + GBasecon.Input.Length;
    UINT32 ViewStart = GBasecon.Input.ViewStart;
    UINT32 WinW      = GBasecon.Width;
    UINT32 FirstRow  = GBasecon.Input.PromptRow;

    UINT32 RowCount = (TotalLen - ViewStart + WinW - 1) / WinW;
    if (RowCount == 0) RowCount = 1;

    for (UINT32 R = 0; R < RowCount; R++) {
        UINT32 Y = FirstRow + R;
        if (Y >= GBasecon.Height) break;

        for (UINT32 X = 0; X < WinW; X++) {
            UINT32 I = ViewStart + R * WinW + X;
            CHAR Ch;
            if (I < PromptLen) Ch = GBasecon.Prompt[I];
            else if (I < TotalLen) Ch = GBasecon.Input.Buffer[I - PromptLen];
            else Ch = ' ';
            BaseconCell *C = &GBasecon.Screen[Y][X];
            C->Ch = Ch;
            C->Fg = GBasecon.Fg;
            C->Bg = GBasecon.Bg;
        }
    }
}

/* ============================================================================
 * Input processing (kconsole thread)
 *
 * No GdlPresent. No full-line redraws except on ViewStart change.
 * ========================================================================== */

VOID BaseconProcessKey(UINT8 ScanCode, CHAR Ascii, UINT8 Modifiers, BOOL Pressed) {
    if (!GBasecon.Initialized || !BaseconEnabled) return;
    if (!Pressed) return;

    if (GBasecon.PromptPending) {
    	if (GConsoleOutTask) TaskWakeup(GConsoleOutTask);
    	return;
    }

    UINT8 CharCode = (UINT8)Ascii;

    /* Ctrl+Shift+C — copy selection to clipboard. */
    if (ScanCode == 0x2E &&
        (Modifiers & (MOD_CTRL | MOD_SHIFT)) == (MOD_CTRL | MOD_SHIFT)) {
        ConsoleSelectionCopyToClipboard();
        BaseconRequestPresent();
        return;
    }

    /* Ctrl+Shift+V — paste from clipboard into the input line. */
    if (ScanCode == 0x2F &&
        (Modifiers & (MOD_CTRL | MOD_SHIFT)) == (MOD_CTRL | MOD_SHIFT)) {

        /*
         * 512 bytes is enough: the input line is capped at
         * BASECON_INPUT_BUFFER_SIZE - 1 = 255 characters, anything
         * longer cannot be pasted anyway. Using CLIPBOARD_MAX_SIZE
         * (64 KB) here would blow the 16 KB kernel stack.
         */
        CHAR ClipBuf[512];
        UINT32 N = ClipboardGet(ClipBuf, sizeof(ClipBuf));
        if (N == 0) return;

        UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
        if (!GBasecon.InputMode) {
            SpinLockReleaseIrq(&GBasecon.Lock, Flags);
            return;
        }

        CHAR   *Buffer   = GBasecon.Input.Buffer;
        UINT32 *Len      = &GBasecon.Input.Length;
        UINT32 *Cursor   = &GBasecon.Input.CursorPos;
        UINT32  Max      = BASECON_INPUT_BUFFER_SIZE - 1;

        /* Snapshot the cursor position BEFORE we mutate the buffer.
         * BaseconInputRedrawAfterEditLocked needs the old position
         * to know which cells changed. */
        UINT32 OldCursorPos = *Cursor;

        BaseconEraseCursor();

        for (UINT32 I = 0; I < N && *Len < Max; I++) {
            CHAR Ch = ClipBuf[I];

            /* Skip control characters and newlines. Paste is
             * line-oriented: a multi-line clipboard is flattened
             * into one line. */
            if ((UINT8)Ch < 0x20 || Ch == 0x7F) continue;

            for (UINT32 K = *Len; K > *Cursor; K--) {
                Buffer[K] = Buffer[K - 1];
            }
            Buffer[*Cursor] = Ch;
            (*Len)++;
            (*Cursor)++;
        }
        Buffer[*Len] = '\0';

        BaseconInputRecalcViewStartLocked();
        BaseconSyncInputRowLocked();
        BaseconInputRedrawAfterEditLocked(OldCursorPos, 1);

        SpinLockReleaseIrq(&GBasecon.Lock, Flags);

        BaseconRequestPresent();
        return;
    }

    /* Esc — clear selection. */
    if (ScanCode == 0x01) {
        ConsoleSelectionClear();
        BaseconRedrawFull();
        return;
    }

    BOOL NeedPresent = FALSE;

    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);

    if (!GBasecon.InputMode) {
        if ((CharCode >= 0x20 && CharCode <= 0x7E) ||
            (CharCode >= 0x80 && CharCode <= 0xBF) ||
            CharCode == '\n' || CharCode == '\r' ||
            CharCode == '\t' || CharCode == '\b') {
            BaseconPutCharLocked(Ascii);
            NeedPresent = TRUE;
        }
        SpinLockReleaseIrq(&GBasecon.Lock, Flags);
        if (NeedPresent) BaseconRequestPresent();
        return;
    }

    CHAR   *Buffer       = GBasecon.Input.Buffer;
    UINT32 *Len          = &GBasecon.Input.Length;
    UINT32 *CursorPos    = &GBasecon.Input.CursorPos;
    UINT32  MaxInputChars = BASECON_INPUT_BUFFER_SIZE - 1;

    switch (ScanCode) {
    case 0x1C: { /* Enter */
        BaseconEraseCursor();
        BaseconPutCharLocked('\n');

        if (*Len > 0) {
            if (GBasecon.History.Count < BASECON_HISTORY_SIZE) {
                StrCpy(GBasecon.History.Lines[GBasecon.History.Count], Buffer);
                GBasecon.History.Count++;
            } else {
                for (UINT32 I = 0; I < BASECON_HISTORY_SIZE - 1; I++) {
                    StrCpy(GBasecon.History.Lines[I],
                           GBasecon.History.Lines[I + 1]);
                }
                StrCpy(GBasecon.History.Lines[BASECON_HISTORY_SIZE - 1], Buffer);
            }
            GBasecon.History.Current = GBasecon.History.Count;
        }

        BaseconInputCallback Cb = GInputCallback;
        VOID *CbData = GInputCallbackUserData;
        CHAR CbBuffer[BASECON_INPUT_BUFFER_SIZE];
        StrnCpy(CbBuffer, Buffer, sizeof(CbBuffer) - 1);
        CbBuffer[sizeof(CbBuffer) - 1] = '\0';

        *Len = 0;
        *CursorPos = 0;
        GBasecon.Input.ViewStart = 0;
        Buffer[0] = '\0';

    	GBasecon.Input.PromptRow = BASECON_PROMPT_ROW_INVALID;
    	GBasecon.PromptPending   = TRUE;

        BOOL NeedRestart = !GBasecon.WaitingForProgram;
        SpinLockReleaseIrq(&GBasecon.Lock, Flags);

        BaseconRequestPresent();
        if (Cb) Cb(CbBuffer, CbData);
        return;
    }

    case 0x0E: { /* Backspace */
        if (*CursorPos > 0) {
            BaseconEraseCursor();
            UINT32 OldPos = *CursorPos;

            for (UINT32 I = *CursorPos - 1; I + 1 < *Len; I++) {
                Buffer[I] = Buffer[I + 1];
            }
            (*Len)--;
            (*CursorPos)--;
            Buffer[*Len] = '\0';

            BaseconInputRecalcViewStartLocked();
            BaseconSyncInputRowLocked();
            BaseconInputRedrawAfterEditLocked(OldPos, 0);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x53: { /* Delete */
        if (*CursorPos < *Len) {
            BaseconEraseCursor();
            UINT32 OldPos = *CursorPos;

            for (UINT32 I = *CursorPos; I + 1 < *Len; I++) {
                Buffer[I] = Buffer[I + 1];
            }
            (*Len)--;
            Buffer[*Len] = '\0';

            BaseconInputRecalcViewStartLocked();
            BaseconSyncInputRowLocked();
            BaseconInputRedrawAfterEditLocked(OldPos, 1);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x4B: { /* Left */
        if (*CursorPos > 0) {
            BaseconEraseCursor();
            UINT32 OldPos = *CursorPos;
            (*CursorPos)--;
            BaseconInputRecalcViewStartLocked();
            BaseconInputRedrawAfterEditLocked(OldPos, 0);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x4D: { /* Right */
        if (*CursorPos < *Len) {
            BaseconEraseCursor();
            UINT32 OldPos = *CursorPos;
            (*CursorPos)++;
            BaseconInputRecalcViewStartLocked();
            BaseconInputRedrawAfterEditLocked(OldPos, 0);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x47: { /* Home */
        if (*CursorPos != 0) {
            BaseconEraseCursor();
            *CursorPos = 0;
            BaseconInputRecalcViewStartLocked();
            BaseconInputRedrawLineLocked();
            BaseconDrawCursor(TRUE);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x4F: { /* End */
        if (*CursorPos != *Len) {
            BaseconEraseCursor();
            *CursorPos = *Len;
            BaseconInputRecalcViewStartLocked();
            BaseconInputRedrawLineLocked();
            BaseconDrawCursor(TRUE);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x48: { /* Up (history) */
        if (GBasecon.History.Current > 0) {
            BaseconEraseCursor();
            GBasecon.History.Current--;
            StrCpy(Buffer, GBasecon.History.Lines[GBasecon.History.Current]);
            *Len = (UINT32)StrLen(Buffer);
            *CursorPos = *Len;
            GBasecon.Input.ViewStart = 0;
            BaseconInputRecalcViewStartLocked();
            BaseconSyncInputRowLocked();
            BaseconInputRedrawLineLocked();
            BaseconDrawCursor(TRUE);
            NeedPresent = TRUE;
        }
        break;
    }

    case 0x50: { /* Down (history) */
        if (GBasecon.History.Current < GBasecon.History.Count) {
            BaseconEraseCursor();
            GBasecon.History.Current++;
            if (GBasecon.History.Current < GBasecon.History.Count) {
                StrCpy(Buffer, GBasecon.History.Lines[GBasecon.History.Current]);
            } else {
                Buffer[0] = '\0';
            }
            *Len = (UINT32)StrLen(Buffer);
            *CursorPos = *Len;
            GBasecon.Input.ViewStart = 0;
            BaseconInputRecalcViewStartLocked();
            BaseconSyncInputRowLocked();
            BaseconInputRedrawLineLocked();
            BaseconDrawCursor(TRUE);
            NeedPresent = TRUE;
        }
        break;
    }

    default: {
        if ((CharCode >= 0x20 && CharCode <= 0x7E) ||
            (CharCode >= 0x80 && CharCode <= 0xBF)) {
            if (*Len >= MaxInputChars) break;
            BaseconEraseCursor();

            UINT32 OldPos = *CursorPos;
            for (UINT32 I = *Len; I > *CursorPos; I--) {
                Buffer[I] = Buffer[I - 1];
            }
            Buffer[*CursorPos] = Ascii;
            (*Len)++;
            (*CursorPos)++;
            Buffer[*Len] = '\0';

            BaseconInputRecalcViewStartLocked();
            BaseconSyncInputRowLocked();
            BaseconInputRedrawAfterEditLocked(OldPos, 1);
            NeedPresent = TRUE;
        }
        break;
    }
    }

    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    if (NeedPresent) BaseconRequestPresent();
}

/* ============================================================================
 * Public output API
 * ========================================================================== */

VOID BaseconPutChar(CHAR C) {
    if (!GBasecon.Initialized || !BaseconEnabled) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
    BaseconPutCharLocked(C);
    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    BaseconRequestPresent();
}

VOID BaseconPutString(CONST CHAR *Str) {
    if (!Str) return;
    if (!GBasecon.Initialized || !BaseconEnabled) {
        KLogPrint(Str);
        return;
    }
    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
    BaseconPutStringLocked(Str);
    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    BaseconRequestPresent();
}

INT BaseconPrintf(BaseconMsgType Type, CONST CHAR *Fmt, ...) {
    if (!Fmt) RETURN(INCORRECT_VALUE);

    CHAR Buffer[1024];
    VA_LIST Args;
    VaStart(Args, Fmt);
    INT Result = VsnPrintf(Buffer, sizeof(Buffer), Fmt, Args);
    VaEnd(Args);
    if (Result <= 0) RETURN(Result);

    CONST CHAR *Prefix = NULLPTR;
    switch (Type) {
        case BASECON_TYPE_ERROR:   Prefix = "E: "; break;
        case BASECON_TYPE_INFO:    Prefix = "I: "; break;
        case BASECON_TYPE_SUCCESS: Prefix = "S: "; break;
        case BASECON_TYPE_WARNING: Prefix = "W: "; break;
        default: break;
    }

    if (Prefix) BaseconPutString(Prefix);
    BaseconPutString(Buffer);
    RETURN(Result);
}

VOID BaseconCheckProgramStatus(VOID) {
    if (!GBasecon.WaitingForProgram) return;
    if (!TaskIsAlive(GBasecon.WaitingPid)) {
        GBasecon.WaitingForProgram = FALSE;
        GBasecon.WaitingPid = -1;
        BaseconInputStart();
    }
}

VOID BaseconSetColors(FramebufferColor Fg, FramebufferColor Bg) {
    if (!GBasecon.Initialized) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
    GBasecon.Fg = Fg;
    GBasecon.Bg = Bg;
    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
}

Basecon *BaseconGet(VOID) {
    if (!BaseconEnabled) return NULLPTR;
    return GBasecon.Initialized ? &GBasecon : NULLPTR;
}

VOID BaseconSetEnabled(BOOL Enabled) {
    if (BaseconEnabled == Enabled) return;
    BaseconEnabled = Enabled;
    if (Enabled) BaseconRequestPresent();
}

VOID BaseconClear(VOID) {
    if (!GBasecon.Initialized || !BaseconEnabled) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);

    GBasecon.CursorX = 0;
    GBasecon.CursorY = 0;
    for (UINT32 Y = 0; Y < GBasecon.Height; Y++) {
        for (UINT32 X = 0; X < GBasecon.Width; X++) {
            GBasecon.Screen[Y][X].Ch = ' ';
            GBasecon.Screen[Y][X].Fg = GBasecon.Fg;
            GBasecon.Screen[Y][X].Bg = GBasecon.Bg;
        }
    }
    BaseconClearScreen(GBasecon.Bg);

    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    GdlMarkFullDirty(BaseconLayer());
    BaseconRequestPresent();
}

VOID BaseconSetPrompt(CONST CHAR *Prompt) {
    if (!GBasecon.Initialized) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
    if (Prompt) {
        StrnCpy(GBasecon.Prompt, Prompt, sizeof(GBasecon.Prompt) - 1);
        GBasecon.Prompt[sizeof(GBasecon.Prompt) - 1] = '\0';
    } else {
        GBasecon.Prompt[0] = '\0';
    }
    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
}

VOID BaseconInputStart(VOID) {
    COMLOG("[4] BaseconInputStart: enabled=%d init=%d consoleTask=%p",
     BaseconEnabled, GBasecon.Initialized, GConsoleTask);
    if (!GBasecon.Initialized || !BaseconEnabled) {
        COMLOG("[4] !!! EARLY EXIT !!!");
        return;
    }
    if (GBasecon.WaitingForProgram) return;

    VfsUpdateCurrentPath();

    if (!GBaseconSubscribed) {
        if (Ps2KeyboardSubscribe(KeyboardHandler, NULLPTR) == SUCCESS) {
            GBaseconSubscribed = TRUE;
        }
    }

    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);

    /* NEW: erase the text cursor at its OLD position before we
     * invalidate PromptRow. Otherwise it stays drawn on screen
     * until the next blink tick, which will erase it at the NEW
     * (invalid) position and leave a ghost. */
    BaseconEraseCursor();

    GBasecon.InputMode = TRUE;
    GBasecon.Input.Length = 0;
    GBasecon.Input.CursorPos = 0;
    GBasecon.Input.ViewStart = 0;
    GBasecon.Input.Buffer[0] = '\0';
    GBasecon.PromptPending = TRUE;

    /* NEW: until kconsoleout prints the prompt, PromptRow is stale.
     * Any BaseconDrawCursor / BaseconEraseCursor must do nothing. */
    GBasecon.Input.PromptRow = BASECON_PROMPT_ROW_INVALID;

    GBasecon.CursorBlinkShow = TRUE;
    GBasecon.CursorBlinkOn   = FALSE;

    SpinLockReleaseIrq(&GBasecon.Lock, Flags);

    BaseconRequestPresent();

    if (GConsoleTask) TaskWakeup(GConsoleTask);
}

VOID BaseconInputEnd(VOID) {
    if (!GBasecon.Initialized) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
    BaseconEraseCursor();
    GBasecon.InputMode = FALSE;
    GBasecon.CursorBlinkShow = FALSE;
    GBasecon.CursorBlinkOn   = FALSE;
    SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    BaseconRequestPresent();
}

CONST CHAR* BaseconGetInput(VOID) {
    if (!GBasecon.Initialized) return NULLPTR;
    return GBasecon.Input.Buffer;
}

BOOL BaseconIsInputMode(VOID) {
    return GBasecon.InputMode;
}

VOID BaseconSetInputCallback(BaseconInputCallback Callback, VOID *UserData) {
    GInputCallback = Callback;
    GInputCallbackUserData = UserData;
}

STATIC VOID KeyboardHandler(KeyEvent *Event, VOID *UserData) {
    (VOID)UserData;
    if (!Event) return;
    BaseconQueueKey(Event->RawScanCode, Event->Ascii, Event->Modifiers,
                    Event->State == KEY_STATE_PRESSED);
}

/* ============================================================================
 * INIT
 * ========================================================================== */

INT BaseconInit(Framebuffer *FB) {
    if (!FB || !FB->Initialized) RETURN(INCORRECT_VALUE);
    if (!FB->BackBuffer) RETURN(NO_MEMORY);

    MemSet(&GBasecon, 0, sizeof(Basecon));

    GBasecon.FB = FB;
    GBasecon.Width = FB->Width / FONT_WIDTH;
    GBasecon.Height = FB->Height / FONT_LINE_HEIGHT;
    if (GBasecon.Width == 0) GBasecon.Width = 1;
    if (GBasecon.Height == 0) GBasecon.Height = 1;
    if (GBasecon.Width > BASECON_MAX_WIDTH) GBasecon.Width = BASECON_MAX_WIDTH;
    if (GBasecon.Height > BASECON_MAX_HEIGHT) GBasecon.Height = BASECON_MAX_HEIGHT;

    GBasecon.Fg = RGB_TO_COLOR(RGB_GRAY);
    GBasecon.Bg = RGB_TO_COLOR(RGB_BLACK);
    GBasecon.Initialized = TRUE;
    GBasecon.InputMode = FALSE;
    GBasecon.Input.Length = 0;
    GBasecon.Input.CursorPos = 0;
    GBasecon.Input.ViewStart = 0;
    GBasecon.Input.Buffer[0] = '\0';
    GBasecon.History.Count = 0;
    GBasecon.History.Current = 0;
    StrCpy(GBasecon.Prompt, "2kOS> ");
    GBaseconSubscribed = FALSE;
    GBasecon.CursorX = 0;
    GBasecon.CursorY = 0;
    GBasecon.CursorVisible = TRUE;
    GBasecon.WaitingForProgram = FALSE;
    GBasecon.WaitingPid = -1;
    GBasecon.CursorBlinkMs = 500;
    GBasecon.CursorBlinkShow = FALSE;
    GBasecon.CursorBlinkOn   = FALSE;
    GBasecon.AnsiState = 0;
    GBasecon.AnsiPriv = 0;
    GBasecon.AnsiParamCount = 0;
    GBasecon.AnsiParamCur = 0;
    GBasecon.AnsiParamValid = FALSE;
    GBasecon.SavedCursorX = 0;
    GBasecon.SavedCursorY = 0;

    for (UINT32 Y = 0; Y < GBasecon.Height; Y++) {
        for (UINT32 X = 0; X < GBasecon.Width; X++) {
            GBasecon.Screen[Y][X].Ch = ' ';
            GBasecon.Screen[Y][X].Fg = GBasecon.Fg;
            GBasecon.Screen[Y][X].Bg = GBasecon.Bg;
        }
    }

    GRunning = TRUE;
    SpinLockInit(&GBasecon.Lock);

    if (GdlLayerOf(0)) {
        BaseconEnabled = TRUE;
        BaseconClear();
        BaseconEnabled = FALSE;
    } else {
        FramebufferClearBackRaw(0xFF000000u);
        FramebufferSwapBuffers();
    }

    RETURN(SUCCESS);
}

/* ============================================================================
 * KCONSOLE — input thread
 * ========================================================================== */

STATIC VOID ConsoleThread(VOID) {
    GConsoleTask = GetCurrentTask();

    while (GRunning) {
        if (BaseconIsReadingLine()) {
            /* ksession owns the keyboard. Sleep until BaseconReadLine
             * finishes and BaseconInputStart wakes us. */
            GKeyQueue.Blocked = TRUE;
            TaskBlock();
            continue;
        }

        /* Drain the queue into Basecon. */
        while (GRunning) {
            BaseconKeyEvent Ev;
            BOOL Have = FALSE;

            UINTPTR Flags = SpinLockAcquireIrq(&GKeyQueue.Lock);
            if (GKeyQueue.Head != GKeyQueue.Tail) {
                Ev = GKeyQueue.Events[GKeyQueue.Tail];
                GKeyQueue.Tail = (GKeyQueue.Tail + 1) % BASECON_KEY_QUEUE_SIZE;
                Have = TRUE;
            }
            SpinLockReleaseIrq(&GKeyQueue.Lock, Flags);

            if (Have) {
                if (Ev.Pressed && Ev.Ascii >= 0x20 && Ev.Ascii <= 0x7E) {
                    if (!GBasecon.InputMode) {
                        StdIoWriteTo(StdIoGetDefaultStdin(), &Ev.Ascii, 1);
                    }
                }
                BaseconProcessKey(Ev.ScanCode, Ev.Ascii, Ev.Modifiers, Ev.Pressed);
            }
        }

        if (!GRunning) break;

        UINTPTR Flags = SpinLockAcquireIrq(&GKeyQueue.Lock);
        BOOL NeedBlock = (GKeyQueue.Head == GKeyQueue.Tail);
        if (NeedBlock) GKeyQueue.Blocked = TRUE;
        SpinLockReleaseIrq(&GKeyQueue.Lock, Flags);

        if (NeedBlock) TaskBlock();
    }

    GConsoleTask = NULLPTR;
    TaskExit(0);
}

/* ============================================================================
 * KCONSOLEOUT — output + the ONLY thread that calls GdlPresent
 *
 * Two jobs:
 *   1. Drain \Kernel\Consoles\Basecon into Screen[][] via
 *      BaseconPutCharLocked.
 *   2. Whenever GNeedPresent is set, or the ring was non-empty,
 *      call GdlPresent(FALSE) once.
 *
 * The 16 ms poll interval gives up to 60 FPS for the visible
 * screen, independent of input rate. Holding Backspace at 30 Hz
 * generates 30 dirty cells per second; kconsoleout shows them in
 * 60 Hz batches, so the user sees the cursor move smoothly.
 * ========================================================================== */

STATIC VOID ConsoleOutThread(VOID) {
    GConsoleOutTask = GetCurrentTask();

    GConsoleOutObj = KObjFindByPath("\\Kernel\\Consoles\\Basecon");

    COMLOG("[5] kconsoleout: obj=%p", GConsoleOutObj);
    if (!GConsoleOutObj) {
	COMLOG("[5] !!! KOBJ NOT FOUND — this is the bug !!!");
        GdlLayer *L = BaseconLayer();
        if (L) {
            GdlFillRect(L, 0, 0, GdlGetWidth(), FONT_LINE_HEIGHT * 2,
                        GDL_COLOR(FB_RGB(200, 0, 0)));
            GdlDrawString(L,
                          "kconsoleout: \\Kernel\\Consoles\\Basecon not found!",
                          0, 0, RGB_WHITE,
                          GDL_COLOR(FB_RGB(200, 0, 0)));
            GdlPresent(TRUE);
        }
        GConsoleOutTask = NULLPTR;
        TaskExit(0);
    }

    /* NEW: rate-limit GdlPresent to ~60 Hz. Without this, every
     * console write triggers a full-screen present, which makes
     * scrolling output (e.g. `sysdev tree`) flicker visibly because
     * BaseconScrollUpLocked marks the whole layer dirty. */
    UINT32 Tpm = TimerTicksPerMs();
    if (Tpm == 0) Tpm = 1;
    UINT64 LastPresentMs = 0;

    while (GRunning) {
        BOOL DidSomething = FALSE;

        /* 1. Prompt pending: drain ring, then print prompt synchronously. */
        if (GBasecon.PromptPending) {
            COMLOG("[kconsoleout] PromptPending=TRUE, InputMode=%d\n", 
                              GBasecon.InputMode);

            for (;;) {
                UINT32 Got = 0;
                CHAR Buf[256];
                INT Rc = StdIoReadFrom(GConsoleOutObj, Buf, sizeof(Buf), &Got);
                if (Rc != SUCCESS || Got == 0) break;

                UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
                for (UINT32 I = 0; I < Got; I++) BaseconPutCharLocked(Buf[I]);
                SpinLockReleaseIrq(&GBasecon.Lock, Flags);
                DidSomething = TRUE;
            }

            UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
            if (GBasecon.PromptPending && GBasecon.InputMode) {
		COMLOG("[6] drawing prompt: '%s' row=%u",
         GBasecon.Prompt, GBasecon.Input.PromptRow);

                if (GBasecon.CursorX != 0) {
        	    BaseconPutCharLocked('\n');
    		}
    		GBasecon.Input.PromptRow = GBasecon.CursorY;
    		GBasecon.PromptPending = FALSE;
    		BaseconPutStringLocked(GBasecon.Prompt);
    		BaseconDrawCursor(TRUE);
    		GBasecon.CursorBlinkOn = TRUE;
    		GBasecon.CursorBlinkShow = TRUE;
    		DidSomething = TRUE;

                COMLOG("[kconsoleout] Prompt drawn, cursor at (%d,%d)\n",
                                  GBasecon.CursorX, GBasecon.CursorY);
            }
            SpinLockReleaseIrq(&GBasecon.Lock, Flags);

	    GdlPresent(TRUE);
	    LastPresentMs = TimerTicks() / Tpm;
	    GNeedPresent = FALSE;
        }

        /* 2. Normal ring drain. */
        for (;;) {
            UINT32 Got = 0;
            CHAR Buf[256];
            INT Rc = StdIoReadFrom(GConsoleOutObj, Buf, sizeof(Buf), &Got);
            if (Rc != SUCCESS || Got == 0) break;

            UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
            for (UINT32 I = 0; I < Got; I++) BaseconPutCharLocked(Buf[I]);
            SpinLockReleaseIrq(&GBasecon.Lock, Flags);
            GNeedPresent = TRUE;
            DidSomething = TRUE;
            if (Got < sizeof(Buf)) break;
        }

        /* 3. Selection redraw. */
        if (ConsoleSelectionTakeRedrawFlag()) {
            BaseconRedrawFull();
            DidSomething = TRUE;
            GNeedPresent = TRUE;
        }

        if (DidSomething) {
            GNeedPresent = TRUE;
        }
        if (GNeedPresent) {
            GNeedPresent = FALSE;
            INT Rc = GdlPresent(FALSE);
            (VOID)Rc;
        }
        TimerSleep(1);
    }

    if (GConsoleOutObj) {
        KObjUnref(GConsoleOutObj);
        GConsoleOutObj = NULLPTR;
    }
    GConsoleOutTask = NULLPTR;
    TaskExit(0);
}

/* ============================================================================
 * KCURSORBLINK — no Present, just toggle the cursor cell
 * ========================================================================== */

STATIC VOID ConsoleBlinkThread(VOID) {
    while (GRunning) {
        TimerSleep(GBasecon.CursorBlinkMs ? GBasecon.CursorBlinkMs : 500);

        BOOL NeedPresent = FALSE;
        UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
        if (GBasecon.CursorBlinkShow && GBasecon.InputMode) {
            GBasecon.CursorBlinkOn = !GBasecon.CursorBlinkOn;
            BaseconDrawCursor(GBasecon.CursorBlinkOn);
            NeedPresent = TRUE;
        }
        SpinLockReleaseIrq(&GBasecon.Lock, Flags);

        if (NeedPresent) BaseconRequestPresent();
    }
    TaskExit(0);
}

VOID BaseconStartConsoleThread(VOID) {
    if (!GRunning) return;
    if (GConsoleThreadsStarted) return;

    SpinLockInit(&GKeyQueue.Lock);
    GKeyQueue.Head = 0;
    GKeyQueue.Tail = 0;
    GKeyQueue.Blocked = FALSE;
    GNeedPresent = FALSE;

    if (!GBaseconSubscribed) {
        if (Ps2KeyboardSubscribe(KeyboardHandler, NULLPTR) == SUCCESS) {
            GBaseconSubscribed = TRUE;
        } else {
            StdWarnPrintf("basecon: cannot subscribe to keyboard\n");
        }
    }

    if (!GConsoleTask) {
        INT Pid = TaskCreate(ConsoleThread, 1024 * 1024, "kconsole");
        if (Pid < 0)
            StdWarnPrintf("basecon: failed to start kconsole thread\n");
    }

    if (!GConsoleOutTask) {
        INT Pid = TaskCreate(ConsoleOutThread, 1024 * 1024, "kconsoleout");
        if (Pid < 0)
            StdWarnPrintf("basecon: failed to start kconsoleout thread\n");
    }

    INT Pid = TaskCreate(ConsoleBlinkThread, 1024 * 1024, "kcursorblink");
    if (Pid < 0)
        StdWarnPrintf("basecon: failed to start kcursorblink thread\n");

    GConsoleThreadsStarted = TRUE;
}

VOID BaseconShutdown(BOOL ClearScreen) {
    if (!GRunning && !BaseconEnabled) return;

    GRunning = FALSE;
    if (GConsoleTask)    TaskWakeup(GConsoleTask);
    if (GConsoleOutTask) TaskWakeup(GConsoleOutTask);
    if (GConsoleTask || GConsoleOutTask) TimerSleep(30);

    if (ClearScreen && GBasecon.Initialized) {
        UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
        BaseconClearScreen(GBasecon.Bg);
        SpinLockReleaseIrq(&GBasecon.Lock, Flags);
        GdlPresent(TRUE);
    }

    if (GBaseconSubscribed) {
        Ps2KeyboardUnsubscribe(KeyboardHandler);
        GBaseconSubscribed = FALSE;
    }

    GInputCallback = NULLPTR;
    GInputCallbackUserData = NULLPTR;

    {
        UINTPTR Flags = SpinLockAcquireIrq(&GKeyQueue.Lock);
        GKeyQueue.Head = 0;
        GKeyQueue.Tail = 0;
        GKeyQueue.Blocked = FALSE;
        SpinLockReleaseIrq(&GKeyQueue.Lock, Flags);
    }

    BaseconEnabled = FALSE;

    if (GBasecon.Initialized) {
        UINTPTR Flags = SpinLockAcquireIrq(&GBasecon.Lock);
        GBasecon.InputMode = FALSE;
        GBasecon.WaitingForProgram = FALSE;
        GBasecon.WaitingPid = -1;
        GBasecon.Input.Length = 0;
        GBasecon.Input.CursorPos = 0;
        GBasecon.Input.ViewStart = 0;
        GBasecon.Input.Buffer[0] = '\0';
        SpinLockReleaseIrq(&GBasecon.Lock, Flags);
    }

    GConsoleThreadsStarted = FALSE;
}

BOOL BaseconIsShutdown(VOID) {
    return !GRunning;
}

BOOL BaseconIsReadingLine(VOID) {
    return GReadLineMode;
}

BOOL BaseconReadLineEx(CONST CHAR *Prompt, CHAR *Out, UINT32 MaxLen,
                       UINT8 EchoMode) {
    if (!Out || MaxLen == 0) return FALSE;
    Out[0] = '\0';
    if (!GBasecon.Initialized || !BaseconEnabled) return FALSE;

    if (Prompt) BaseconPutString(Prompt);

    GReadLineMode = TRUE;
    GReadLineDone = FALSE;
    GReadLineTask = GetCurrentTask();

    UINT32 Len = 0;

    for (;;) {
        BaseconKeyEvent Ev;

        UINTPTR Flags = SpinLockAcquireIrq(&GKeyQueue.Lock);
        BOOL Have = (GKeyQueue.Head != GKeyQueue.Tail);
        if (Have) {
            Ev = GKeyQueue.Events[GKeyQueue.Tail];
            GKeyQueue.Tail = (GKeyQueue.Tail + 1) % BASECON_KEY_QUEUE_SIZE;
        } else {
            GKeyQueue.Blocked = TRUE;
        }
        SpinLockReleaseIrq(&GKeyQueue.Lock, Flags);

        if (!Have) {
            GReadLineTask = GetCurrentTask();
            TaskBlock();
            if (!GRunning) {
                GReadLineMode = FALSE;
                GReadLineTask = NULLPTR;
                if (GConsoleTask) TaskWakeup(GConsoleTask);
                return FALSE;
            }
            continue;
        }

        if (!Ev.Pressed) continue;

        UINT8 Sc = Ev.ScanCode;
        CHAR  A  = Ev.Ascii;

        /* Enter */
        if (Sc == 0x1C) {
            BaseconPutChar('\n');          /* always: end of line */
            Out[Len] = '\0';
            GReadLineMode = FALSE;
            GReadLineTask = NULLPTR;
            if (GConsoleTask) TaskWakeup(GConsoleTask);
            return TRUE;
        }

        /* Backspace */
        if (Sc == 0x0E) {
            if (Len > 0) {
                Len--;
                if (EchoMode == BASECON_ECHO_YES) {
                    BaseconPutString("\b \b");
                } else if (EchoMode == BASECON_ECHO_STAR) {
                    BaseconPutString("\b \b");
                }
                /* ECHO_NONE: still erase one * from the screen? */
                /* We printed '*' for each char, so erase it. */
                /* Actually: in ECHO_NONE we print nothing, so nothing
                 * to erase. In ECHO_STAR we printed '*', so erase. */
            }
            continue;
        }

        /* Escape / Ctrl+C — abort */
        if (Sc == 0x01) {
            GReadLineMode = FALSE;
            GReadLineTask = NULLPTR;
            if (GConsoleTask) TaskWakeup(GConsoleTask);
            return FALSE;
        }

        /* Printable ASCII */
        if (A >= 0x20 && A <= 0x7E) {
            if (Len + 1 >= MaxLen) continue;
            Out[Len++] = A;

            if (EchoMode == BASECON_ECHO_YES) {
                CHAR Buf[2] = { A, '\0' };
                BaseconPutString(Buf);
            } else if (EchoMode == BASECON_ECHO_STAR) {
                CHAR Buf[2] = { '*', '\0' };
                BaseconPutString(Buf);
            }
            /* ECHO_NONE: print nothing */
        }
    }
}

BOOL BaseconReadLine(CONST CHAR *Prompt, CHAR *Out,
                                   UINT32 MaxLen, BOOL Echo) {
    return BaseconReadLineEx(Prompt, Out, MaxLen,
                             Echo ? BASECON_ECHO_YES : BASECON_ECHO_NONE);
}
