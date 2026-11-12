#include <Gui/ConsoleSelection.h>
#include <Drivers/Ps2/Ps2Mouse.h>
#include <Drivers/Framebuffer.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <Clipboard.h>
#include <SpinLock.h>
#include <Basecon.h>
#include <Return.h>
#include <Types.h>

/* ============================================================================
 * State
 * ========================================================================== */

typedef struct {
    /* Anchor = where the left button went down.
     * Cursor = where the mouse is now.
     * The rectangle is (min .. max) of the two, normalized on read. */
    INT32 AnchorX, AnchorY;
    INT32 CursorX, CursorY;

    BOOL  Active;   /* a rectangle exists (press happened) */
    BOOL  Drag;     /* left button is currently held after the press */
} ConsoleSelectionState;

STATIC ConsoleSelectionState GState = {0};
STATIC SpinLock              GSelectionLock;
STATIC BOOL                  GInitialized = FALSE;

volatile BOOL                GConsoleSelectionNeedRedraw = FALSE;

/* ============================================================================
 * Coordinate helpers
 * ========================================================================== */

/*
 * Convert a screen pixel to a cell. Clamps to the visible Basecon
 * grid. Uses BaseconGet() to know the grid size, but does not take
 * GBasecon.Lock (the size is fixed after BaseconInit).
 */
STATIC VOID ConsoleSelectionPixToCell(INT32 Px, INT32 Py,
                                       INT32 *OutCx, INT32 *OutCy) {
    INT32 Cx = Px / FONT_WIDTH;
    INT32 Cy = Py / FONT_LINE_HEIGHT;

    Basecon *B = BaseconGet();
    if (B) {
        if (Cx < 0) Cx = 0;
        if (Cy < 0) Cy = 0;
        if (Cx >= (INT32)B->Width)  Cx = (INT32)B->Width  - 1;
        if (Cy >= (INT32)B->Height) Cy = (INT32)B->Height - 1;
    } else {
        if (Cx < 0) Cx = 0;
        if (Cy < 0) Cy = 0;
    }

    *OutCx = Cx;
    *OutCy = Cy;
}

/*
 * Normalize the selection to a top-left / bottom-right rectangle.
 * Both ends are *inclusive* in cell coordinates: a click at (5, 3)
 * and drag to (9, 3) selects columns 5..9, i.e. 5 cells. This is
 * what terminal emulators do.
 */
STATIC VOID ConsoleSelectionNormLocked(INT32 *X0, INT32 *Y0,
                                        INT32 *X1, INT32 *Y1) {
    if (GState.AnchorY < GState.CursorY ||
       (GState.AnchorY == GState.CursorY &&
        GState.AnchorX <= GState.CursorX)) {
        *X0 = GState.AnchorX;
        *Y0 = GState.AnchorY;
        *X1 = GState.CursorX;
        *Y1 = GState.CursorY;
    } else {
        *X0 = GState.CursorX;
        *Y0 = GState.CursorY;
        *X1 = GState.AnchorX;
        *Y1 = GState.AnchorY;
    }
}

/* ============================================================================
 * Init / shutdown
 * ========================================================================== */

STATIC VOID ConsoleSelectionMouseCb(MouseEvent *Event, VOID *UserData) {
    (VOID)UserData;
    if (!Event) return;

    /* The mouse event carries deltas, not absolute position. The
     * absolute position lives in Gui/Cursor.c (GCursor.X/Y). We
     * therefore do NOT subscribe here; instead, Cursor.c forwards
     * ConsoleSelectionOnMouse() with the absolute position after
     * it has clamped the cursor. This callback exists only to
     * keep the subscription model uniform — it is not used. */
}

INT ConsoleSelectionInit(VOID) {
    if (GInitialized) return SUCCESS;

    MemSet(&GState, 0, sizeof(GState));
    SpinLockInit(&GSelectionLock);
    GConsoleSelectionNeedRedraw = FALSE;
    GInitialized = TRUE;

    StdOutPrintf("console selection: initialized\n");
    return SUCCESS;
}

VOID ConsoleSelectionShutdown(VOID) {
    if (!GInitialized) return;
    ConsoleSelectionReset();
    GInitialized = FALSE;
}

/* ============================================================================
 * Mouse handling (called from Cursor.c, IRQ context)
 * ========================================================================== */

VOID ConsoleSelectionOnMouse(INT32 Px, INT32 Py,
                              BOOL LeftNow, BOOL LeftPrev) {
    if (!GInitialized) return;

    INT32 Cx, Cy;
    ConsoleSelectionPixToCell(Px, Py, &Cx, &Cy);

    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);

    /* Press: start a fresh selection. */
    if (!LeftPrev && LeftNow) {
        GState.AnchorX = Cx;
        GState.AnchorY = Cy;
        GState.CursorX = Cx;
        GState.CursorY = Cy;
        GState.Active  = TRUE;
        GState.Drag    = TRUE;
        GConsoleSelectionNeedRedraw = TRUE;
        SpinLockReleaseIrq(&GSelectionLock, F);
        return;
    }

    /* Drag: extend the selection. Only mark dirty if the cell
     * actually changed (mouse events are high-frequency; we don't
     * want to trigger a full redraw on every 1-pixel move). */
    if (LeftPrev && LeftNow && GState.Drag) {
        if (Cx != GState.CursorX || Cy != GState.CursorY) {
            GState.CursorX = Cx;
            GState.CursorY = Cy;
            GConsoleSelectionNeedRedraw = TRUE;
        }
        SpinLockReleaseIrq(&GSelectionLock, F);
        return;
    }

    /* Release: keep the selection, stop dragging. A subsequent
     * press will start a new one. */
    if (LeftPrev && !LeftNow && GState.Drag) {
        GState.Drag = FALSE;
        GConsoleSelectionNeedRedraw = TRUE;
        SpinLockReleaseIrq(&GSelectionLock, F);
        return;
    }

    SpinLockReleaseIrq(&GSelectionLock, F);
}

/* ============================================================================
 * Coverage query (called from BaseconDrawCell, under GBasecon.Lock)
 * ========================================================================== */

BOOL ConsoleSelectionCovers(UINT32 X, UINT32 Y) {
    if (!GInitialized) return FALSE;

    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);

    if (!GState.Active) {
        SpinLockReleaseIrq(&GSelectionLock, F);
        return FALSE;
    }

    INT32 X0, Y0, X1, Y1;
    ConsoleSelectionNormLocked(&X0, &Y0, &X1, &Y1);

    SpinLockReleaseIrq(&GSelectionLock, F);

    INT32 Xs = (INT32)X;
    INT32 Ys = (INT32)Y;

    if (Ys < Y0 || Ys > Y1) return FALSE;
    if (Ys == Y0 && Xs < X0) return FALSE;
    if (Ys == Y1 && Xs > X1) return FALSE;
    return TRUE;
}

/* ============================================================================
 * Copy to clipboard
 * ========================================================================== */

UINT32 ConsoleSelectionCopyToClipboard(VOID) {
    if (!GInitialized) return 0;

    Basecon *B = BaseconGet();
    if (!B) return 0;

    INT32 X0, Y0, X1, Y1;
    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);
    if (!GState.Active) {
        SpinLockReleaseIrq(&GSelectionLock, F);
        return 0;
    }
    ConsoleSelectionNormLocked(&X0, &Y0, &X1, &Y1);
    SpinLockReleaseIrq(&GSelectionLock, F);

    if (X0 < 0) X0 = 0;
    if (Y0 < 0) Y0 = 0;
    if (X1 >= (INT32)B->Width)  X1 = (INT32)B->Width  - 1;
    if (Y1 >= (INT32)B->Height) Y1 = (INT32)B->Height - 1;
    if (X0 > X1 || Y0 > Y1) return 0;

    CHAR Out[CLIPBOARD_MAX_SIZE];
    UINT32 Len = 0;

    for (INT32 Y = Y0; Y <= Y1 && Len + 2 < sizeof(Out); Y++) {
        INT32 RowX0 = (Y == Y0) ? X0 : 0;
        INT32 RowX1 = (Y == Y1) ? X1 : (INT32)B->Width - 1;

        /* Trim trailing blanks on this row. Keep leading blanks
         * (e.g. the prompt indent). */
        INT32 Last = RowX1;
        while (Last > RowX0) {
            CHAR C = B->Screen[Y][Last].Ch;
            if (C != ' ' && C != '\0') break;
            Last--;
        }

        for (INT32 X = RowX0; X <= Last; X++) {
            CHAR C = B->Screen[Y][X].Ch;
            if (C == '\0') C = ' ';
            Out[Len++] = C;
            if (Len + 2 >= sizeof(Out)) break;
        }

        if (Y < Y1) Out[Len++] = '\n';
    }
    Out[Len] = '\0';

    if (Len == 0) return 0;

    ClipboardSet(Out, Len);
    return Len;
}

/* ============================================================================
 * Clear / reset / scroll
 * ========================================================================== */

VOID ConsoleSelectionClear(VOID) {
    if (!GInitialized) return;

    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);
    BOOL WasActive = GState.Active;
    GState.Active = FALSE;
    GState.Drag   = FALSE;
    SpinLockReleaseIrq(&GSelectionLock, F);

    if (WasActive) GConsoleSelectionNeedRedraw = TRUE;
}

VOID ConsoleSelectionReset(VOID) {
    if (!GInitialized) return;

    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);
    BOOL WasActive = GState.Active;
    MemSet(&GState, 0, sizeof(GState));
    SpinLockReleaseIrq(&GSelectionLock, F);

    if (WasActive) GConsoleSelectionNeedRedraw = TRUE;
}

BOOL ConsoleSelectionActive(VOID) {
    if (!GInitialized) return FALSE;
    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);
    BOOL R = GState.Active;
    SpinLockReleaseIrq(&GSelectionLock, F);
    return R;
}

/*
 * Shift the selection when the screen scrolls.
 *
 * RowDelta = -1 means "the text moved up one row". The selection
 * must move up too, so Y0/Y1/AnchorY/CursorY all decrease by 1.
 * If the whole selection falls off the top, it is cleared.
 *
 * Called from BaseconScrollUpLocked under GBasecon.Lock, so we
 * must not take GBasecon.Lock here; GSelectionLock is enough.
 */
VOID ConsoleSelectionScroll(INT RowDelta) {
    if (!GInitialized) return;
    if (RowDelta == 0) return;

    Basecon *B = BaseconGet();
    if (!B) return;

    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);
    if (!GState.Active) {
        SpinLockReleaseIrq(&GSelectionLock, F);
        return;
    }

    GState.AnchorY += RowDelta;
    GState.CursorY += RowDelta;

    INT32 X0, Y0, X1, Y1;
    ConsoleSelectionNormLocked(&X0, &Y0, &X1, &Y1);

    /* If the selection is entirely outside the visible screen,
     * drop it. */
    if (Y1 < 0 || Y0 >= (INT32)B->Height) {
        GState.Active = FALSE;
        GState.Drag   = FALSE;
        GConsoleSelectionNeedRedraw = TRUE;
    } else {
        /* Clamp to the visible area so Covers() does not have to
         * deal with negative rows. */
        if (GState.AnchorY < 0) GState.AnchorY = 0;
        if (GState.CursorY < 0) GState.CursorY = 0;
        if (GState.AnchorY >= (INT32)B->Height) GState.AnchorY = (INT32)B->Height - 1;
        if (GState.CursorY >= (INT32)B->Height) GState.CursorY = (INT32)B->Height - 1;
        GConsoleSelectionNeedRedraw = TRUE;
    }

    SpinLockReleaseIrq(&GSelectionLock, F);
}

/* ============================================================================
 * Redraw flag
 * ========================================================================== */

BOOL ConsoleSelectionTakeRedrawFlag(VOID) {
    if (!GConsoleSelectionNeedRedraw) return FALSE;
    GConsoleSelectionNeedRedraw = FALSE;
    return TRUE;
}

/* ============================================================================
 * Diagnostics
 * ========================================================================== */

VOID ConsoleSelectionDump(VOID) {
    if (!GInitialized) {
        StdOutPrintf("console selection: not initialized\n");
        return;
    }

    UINTPTR F = SpinLockAcquireIrq(&GSelectionLock);

    StdOutPrintf("console selection: active=%u drag=%u anchor=(%d,%d) cursor=(%d,%d)\n",
                 GState.Active ? 1 : 0,
                 GState.Drag ? 1 : 0,
                 GState.AnchorX, GState.AnchorY,
                 GState.CursorX, GState.CursorY);

    SpinLockReleaseIrq(&GSelectionLock, F);
}