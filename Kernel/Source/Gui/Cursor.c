#include <Drivers/Ps2/Ps2Mouse.h>
#include <Gui/ConsoleSelection.h>
#include <Mem/Allocator.h>
#include <Io/StdWarn.h>
#include <Gui/Cursor.h>
#include <Time/Timer.h>
#include <KObj/Mouse.h>
#include <Scheduler.h>
#include <SpinLock.h>
#include <Return.h>
#include <Gdl.h>
#include <Rgb.h>

/* ============================================================================
 * 16x16 cursor bitmap (full arrow with stem)
 * ============================================================================ */

STATIC CONST UINT16 CursorData[16] = {
    0b1100000000000000,
    0b1110000000000000,
    0b1111000000000000,
    0b1111100000000000,
    0b1111110000000000,
    0b1111111000000000,
    0b1111111100000000,
    0b1111111110000000,
    0b1111111111000000,
    0b1111111111100000,
    0b1111111100000000,
    0b1100111100000000,
    0b1000111100000000,
    0b0000011110000000,
    0b0000011110000000,
    0b0000001110000000
};

/* ============================================================================
 * Cursor state
 * ============================================================================ */

typedef struct {
    INT32 X;
    INT32 Y;
    INT32 Width;
    INT32 Height;
    INT32 HotX;
    INT32 HotY;
    BOOL Visible;
    BOOL Initialized;
    UINT32 *Buffer;
    UINT32 Color;
    UINT32 OutlineColor;
    VOLATILE BOOL Dirty;
    VOLATILE BOOL Running;
    VOLATILE BOOL Blocked;
    VOLATILE BOOL FirstMove;
    BOOL LeftButton;
    BOOL RightButton;
    BOOL MiddleButton;
    BOOL Button4;
    BOOL Button5;
    SpinLock Lock;
} MouseCursorState;

STATIC MouseCursorState GCursor = {
    .X = 100,
    .Y = 100,
    .Width = 11,
    .Height = 16,
    .HotX = 0,
    .HotY = 0,
    .Visible = FALSE,
    .Initialized = FALSE,
    .Buffer = NULLPTR,
    .Color = 0xFFFFFFFF,
    .OutlineColor = 0xFF000000,
    .FirstMove = TRUE,
    .LeftButton = FALSE
};

STATIC Task *GCursorTask = NULLPTR;

/* ============================================================================
 * Rendering (outside the lock, writes to GCursor.Buffer)
 * ============================================================================ */

STATIC VOID RenderCursorTo(UINT32 *Buf, INT W, INT H,
                           UINT32 Color, UINT32 OutlineColor) {
    if (!Buf || W <= 0 || H <= 0) return;

    FastMemSet32(Buf, 0, (UINT32)(W * H));

    for (INT Y = 0; Y < H && Y < 16; Y++) {
        UINT16 Row = CursorData[Y];
        for (INT X = 0; X < W && X < 16; X++) {
            UINT16 Bit = 1 << (15 - X);
            if (!(Row & Bit)) continue;

            BOOL IsBorder = FALSE;

            if (Y > 0) {
                UINT16 RowUp = CursorData[Y - 1];
                if (!(RowUp & Bit)) IsBorder = TRUE;
            } else {
                IsBorder = TRUE;
            }

            if (!IsBorder && Y < H - 1) {
                UINT16 RowDown = CursorData[Y + 1];
                if (!(RowDown & Bit)) IsBorder = TRUE;
            }

            if (!IsBorder && X > 0) {
                UINT16 BitLeft = 1 << (15 - (X - 1));
                if (!(Row & BitLeft)) IsBorder = TRUE;
            } else if (!IsBorder && X == 0) {
                IsBorder = TRUE;
            }

            if (!IsBorder && X < W - 1) {
                UINT16 BitRight = 1 << (15 - (X + 1));
                if (!(Row & BitRight)) IsBorder = TRUE;
            } else if (!IsBorder && X == W - 1) {
                IsBorder = TRUE;
            }

            Buf[Y * W + X] = IsBorder ? OutlineColor : Color;
        }
    }
}

/* ============================================================================
 * Update
 *
 * IMPORTANT: kcursor is a thread, but it can be preempted by the PS/2 IRQ
 * (MouseCursorHandler). Therefore GCursor.Lock is acquired via *_Irq —
 * otherwise the PS/2 IRQ could spin forever in while(lock) until kcursor
 * releases the lock, and kcursor cannot continue because it is in the IRQ.
 *
 * The cursor draws into the dedicated cursor layer via GdlCursorSet().
 * If a driver supports a hardware cursor plane, it will use it. Otherwise
 * GDL falls back to a software blit into the same layer.
 * ============================================================================ */

STATIC VOID UpdateCursor(VOID) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    if (!GCursor.Dirty) { SpinLockReleaseIrq(&GCursor.Lock, Flags); return; }

    INT32 X = GCursor.X, Y = GCursor.Y;
    INT32 W = GCursor.Width, H = GCursor.Height;
    INT32 HotX = GCursor.HotX, HotY = GCursor.HotY;
    BOOL Visible = GCursor.Visible;
    UINT32 *Buffer = GCursor.Buffer;
    UINT32 Color = GCursor.Color;
    UINT32 OutlineColor = GCursor.OutlineColor;

    GCursor.Dirty = FALSE;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);

    if (!Buffer) return;

    GdlLayer *CursorLayer = GdlLayerOf(GDL_CURSOR_LAYER_INDEX);
    if (!CursorLayer) return;

    if (!Visible) {
        GdlCursorHide(CursorLayer);
        GdlPresent(FALSE);
        return;
    }

    RenderCursorTo(Buffer, W, H, Color, OutlineColor);

    INT32 DrawX = X - HotX;
    INT32 DrawY = Y - HotY;

    GdlCursorSet(CursorLayer, DrawX, DrawY,
                 (UINT32)W, (UINT32)H, Buffer);
    GdlCursorShow(CursorLayer);
    GdlPresent(FALSE);
}

/* ============================================================================
 * Mouse handler (IRQ context)
 * ============================================================================ */

VOID MouseCursorHandler(MouseEvent *Event, VOID *UserData) {
    if (!Event || !GCursor.Initialized) return;
    (VOID)UserData;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);

    /* Remember previous button state BEFORE updating it. */
    BOOL LeftPrev = GCursor.LeftButton;

    GCursor.X += Event->DeltaX;
    GCursor.Y -= Event->DeltaY;

    INT32 SW = (INT32)GdlGetWidth();
    INT32 SH = (INT32)GdlGetHeight();
    if (SW > 0 && SH > 0) {
        if (GCursor.X < 0) GCursor.X = 0;
        if (GCursor.Y < 0) GCursor.Y = 0;
        if (GCursor.X >= SW) GCursor.X = SW - 1;
        if (GCursor.Y >= SH) GCursor.Y = SH - 1;
    }

    GCursor.LeftButton   = Event->LeftButton;
    GCursor.RightButton  = Event->RightButton;
    GCursor.MiddleButton = Event->MiddleButton;
    GCursor.Button4      = Event->Button4;
    GCursor.Button5      = Event->Button5;

    INT32 Px = GCursor.X;
    INT32 Py = GCursor.Y;

    GCursor.Dirty   = TRUE;
    GCursor.Visible = TRUE;

    BOOL NeedWake = GCursor.Blocked;
    GCursor.Blocked = FALSE;

    SpinLockReleaseIrq(&GCursor.Lock, Flags);

    /* Forward to ConsoleSelection (unchanged). */
    ConsoleSelectionOnMouse(Px, Py, Event->LeftButton, LeftPrev);

    /* Publish the new state to \Device\Mouse. */
    KObjMouseUpdate(Px, Py,
                    Event->LeftButton, Event->RightButton,
                    Event->MiddleButton, Event->Button4, Event->Button5,
                    (UINT32)(SW > 0 ? SW : 0),
                    (UINT32)(SH > 0 ? SH : 0));

    if (NeedWake && GCursorTask) {
        TaskWakeup(GCursorTask);
    }
}

/* ============================================================================
 * kcursor thread
 * ============================================================================ */

STATIC VOID CursorThread(VOID) {
    GCursorTask = GetCurrentTask();

    while (GCursor.Running) {
        UpdateCursor();

        UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
        BOOL NeedBlock = !GCursor.Dirty;
        if (NeedBlock) {
            GCursor.Blocked = TRUE;
        }
        SpinLockReleaseIrq(&GCursor.Lock, Flags);

        if (NeedBlock) {
            TaskBlock();
        }
    }

    TaskExit(0);
}

/* ============================================================================
 * Init
 * ============================================================================ */

INT MouseCursorInit(VOID) {
    if (GCursor.Initialized) return SUCCESS;

    if (GdlGetWidth() == 0 || GdlGetHeight() == 0) return NO_OBJECT;
    if (!Ps2MouseIsPresent()) return NO_OBJECT;

    if (!GdlLayerOf(GDL_CURSOR_LAYER_INDEX)) {
        GdlDevice *Dev = GdlGetPrimaryDevice();
        if (!Dev) return NO_OBJECT;
        INT Rc = GdlCreateLayer(Dev, GDL_CURSOR_LAYER_INDEX, "cursor");
        if (Rc != SUCCESS) return NO_MEMORY;
        GdlEnableLayer(GdlLayerOf(GDL_CURSOR_LAYER_INDEX));
    }

    GCursor.X = (INT32)GdlGetWidth() / 2;
    GCursor.Y = (INT32)GdlGetHeight() / 2;

    UINT32 BufferSize = (UINT32)(GCursor.Width * GCursor.Height) * sizeof(UINT32);
    GCursor.Buffer = (UINT32*)MemoryAllocate(BufferSize);
    if (!GCursor.Buffer) return NO_MEMORY;

    FastMemSet32(GCursor.Buffer, 0,
                 (UINT32)(GCursor.Width * GCursor.Height));

    SpinLockInit(&GCursor.Lock);
    GCursor.Running = TRUE;
    GCursor.Blocked = FALSE;
    GCursor.Initialized = TRUE;

    INT Pid = TaskCreate(CursorThread, KSTACK_SIZE, "kcursor");
    if (Pid < 0) {
        StdWarnPrintf("cursor: failed to start kcursor thread\n");
    }

    Ps2MouseSubscribe(MouseCursorHandler, NULLPTR);
    return SUCCESS;
}

/* ============================================================================
 * Public API
 * ============================================================================ */

VOID MouseCursorSetPosition(INT32 X, INT32 Y) {
    if (!GCursor.Initialized) return;

    INT32 SW = (INT32)GdlGetWidth();
    INT32 SH = (INT32)GdlGetHeight();

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    if (SW > 0 && SH > 0) {
        if (X < 0) X = 0;
        if (Y < 0) Y = 0;
        if (X >= SW) X = SW - 1;
        if (Y >= SH) Y = SH - 1;
    }
    GCursor.X = X;
    GCursor.Y = Y;
    GCursor.Dirty = TRUE;
    GCursor.FirstMove = FALSE;
    GCursor.Visible = TRUE;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorSetHotSpot(INT32 HotX, INT32 HotY) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    if (HotX < 0 || HotX >= GCursor.Width ||
        HotY < 0 || HotY >= GCursor.Height) {
        SpinLockReleaseIrq(&GCursor.Lock, Flags);
        return;
    }
    GCursor.HotX = HotX;
    GCursor.HotY = HotY;
    GCursor.Dirty = TRUE;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorGetHotSpot(INT32 *HotX, INT32 *HotY) {
    if (!GCursor.Initialized || !HotX || !HotY) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    *HotX = GCursor.HotX;
    *HotY = GCursor.HotY;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorGetPosition(INT32 *X, INT32 *Y) {
    if (!GCursor.Initialized || !X || !Y) return;
    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    *X = GCursor.X;
    *Y = GCursor.Y;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorShow(VOID) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    if (!GCursor.Visible) {
        GCursor.Visible = TRUE;
        GCursor.Dirty = TRUE;
    }
    GCursor.FirstMove = FALSE;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorHide(VOID) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    if (GCursor.Visible) {
        GCursor.Visible = FALSE;
        GCursor.Dirty = TRUE;
    }
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorToggle(VOID) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    BOOL WasVisible = GCursor.Visible;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);

    if (WasVisible) MouseCursorHide();
    else            MouseCursorShow();
}

VOID MouseCursorSetColor(FramebufferColor Color) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    GCursor.Color = GDL_COLOR(Color);
    GCursor.Dirty = TRUE;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorSetOutlineColor(FramebufferColor Color) {
    if (!GCursor.Initialized) return;

    UINTPTR Flags = SpinLockAcquireIrq(&GCursor.Lock);
    GCursor.OutlineColor = GDL_COLOR(Color);
    GCursor.Dirty = TRUE;
    SpinLockReleaseIrq(&GCursor.Lock, Flags);
}

VOID MouseCursorSetSize(UINT32 Width, UINT32 Height) {
    (VOID)Width;
    (VOID)Height;
}