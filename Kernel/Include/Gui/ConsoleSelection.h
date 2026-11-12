#pragma once

#include <Types.h>

/*
 * Console text selection.
 *
 * Drag with the left mouse button to select a rectangle of cells in
 * the Basecon screen; Ctrl+Shift+C copies it to the clipboard; Esc
 * clears it. The selection is stored in *cell* coordinates
 * (Screen[Y][X]), not pixels, so it survives redraws and scrolls
 * exactly like a terminal in Linux does.
 *
 * Layering:
 *   - Basecon draws every cell through BaseconDrawCell(), which asks
 *     ConsoleSelectionCovers(X, Y) whether to invert fg/bg.
 *   - ConsoleSelection owns no pixels. It only knows a rectangle of
 *     cells and a flag "needs redraw".
 *   - When the user drags, ConsoleSelectionOnMouse() updates the
 *     rectangle and sets the redraw flag. kconsoleout drains it and
 *     calls BaseconRedrawFull().
 *
 * Lock order (never reversed):
 *   GBasecon.Lock -> GSelectionLock
 *
 * ConsoleSelectionOnMouse() is called from IRQ context (PS/2 mouse
 * dispatch). It only takes GSelectionLock, which is a short spinlock.
 * It never takes GBasecon.Lock, so it never deadlocks against
 * kconsoleout holding GBasecon.Lock across a cell redraw.
 */

extern volatile BOOL GConsoleSelectionNeedRedraw;

/* Lifecycle. Call once, after BaseconInit and after Ps2MouseInit. */
INT  ConsoleSelectionInit(VOID);
VOID ConsoleSelectionShutdown(VOID);

/* Called by MouseCursorHandler on every mouse event. Px/Py are in
 * screen pixels (already clamped to the framebuffer). LeftNow is the
 * current state of the left button; LeftPrev is its state at the
 * previous event (used for press/release edge detection). */
VOID ConsoleSelectionOnMouse(INT32 Px, INT32 Py,
                              BOOL LeftNow, BOOL LeftPrev);

/* True if (X, Y) is inside the current selection rectangle.
 * Called from BaseconDrawCell() under GBasecon.Lock. */
BOOL ConsoleSelectionCovers(UINT32 X, UINT32 Y);

/* Copy the selected text into the clipboard. Returns the number of
 * bytes copied, or 0 if there is nothing selected. Safe to call from
 * BaseconProcessKey without holding GBasecon.Lock. */
UINT32 ConsoleSelectionCopyToClipboard(VOID);

/* Clear the selection (Esc, click in a new place, clear screen, ...). */
VOID ConsoleSelectionClear(VOID);

/* Full reset: clear the selection and forget the anchor. Called by
 * BaseconClear and on shutdown. */
VOID ConsoleSelectionReset(VOID);

/* True if a selection is currently active. */
BOOL ConsoleSelectionActive(VOID);

/* Called by BaseconScrollUpLocked when the screen scrolls by
 * RowDelta text rows (negative = content moves up). Shifts the
 * selection the same way; drops it if it leaves the screen. */
VOID ConsoleSelectionScroll(INT RowDelta);

/*
 * Redraw flag.
 *
 * ConsoleSelectionOnMouse() sets NeedRedraw whenever the selection
 * rectangle changes. kconsoleout polls TakeRedrawFlag() once per
 * 16 ms tick and, if it returns TRUE, calls BaseconRedrawFull().
 *
 * It is a single volatile BOOL with no lock: setting it twice is a
 * no-op, clearing it in kconsoleout races harmlessly with the setter
 * (worst case, one extra redraw).
 */
BOOL ConsoleSelectionTakeRedrawFlag(VOID);
extern volatile BOOL GConsoleSelectionNeedRedraw;

/* Diagnostics. */
VOID ConsoleSelectionDump(VOID);