#pragma once

#include <KObj/KObj.h>
#include <Types.h>

/*
 * KObj Mouse — exposes the current mouse cursor state as a KObj.
 *
 * Path: \Device\Mouse
 *
 * Read semantics:
 *   - Reading sizeof(KObjMouseState) bytes returns the current snapshot.
 *   - Reading more than that returns only sizeof(KObjMouseState).
 *   - Reading less returns a truncated snapshot (still valid).
 *
 * The state is updated from IRQ context (PS/2 mouse handler → Cursor.c),
 * so readers always see a consistent snapshot thanks to a spinlock.
 *
 * Write is not supported (returns NOT_SUPPORTED).
 */

typedef struct {
    INT32  X;             /* screen pixel X (0..width-1)  */
    INT32  Y;             /* screen pixel Y (0..height-1) */
    BOOL   LeftButton;
    BOOL   RightButton;
    BOOL   MiddleButton;
    BOOL   Button4;
    BOOL   Button5;
    UINT32 ScreenWidth;   /* current framebuffer width  */
    UINT32 ScreenHeight;  /* current framebuffer height */
    UINT64 UpdateCount;   /* monotonic counter, bumped on every mouse event */
} KObjMouseState;

/* Lifecycle. Call once, after KObjInit(). */
VOID  KObjInitMouse(VOID);

/* Returns the KObj* of \Device\Mouse (refcount+1, or NULLPTR). */
KObj *KObjGetMouse(VOID);

/* Snapshot the current state into *Out. Safe from any context. */
VOID  KObjMouseSnapshot(KObjMouseState *Out);

/* Called from the mouse IRQ path (Cursor.c) to update the state. */
VOID  KObjMouseUpdate(INT32 X, INT32 Y,
                      BOOL Left, BOOL Right, BOOL Middle,
                      BOOL Btn4, BOOL Btn5,
                      UINT32 ScreenW, UINT32 ScreenH);