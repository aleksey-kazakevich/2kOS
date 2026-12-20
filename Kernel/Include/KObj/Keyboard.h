#pragma once

#include <KObj/KObj.h>
#include <Types.h>

/*
 * KObj Keyboard — exposes the current keyboard state as a KObj.
 *
 * Path: \Device\Keyboard
 *
 * Read semantics:
 *   - Reading sizeof(KObjKeyboardState) bytes returns a snapshot.
 *   - The snapshot contains the set of currently pressed scancodes,
 *     modifier flags, and a monotonic update counter.
 *
 * The state is updated from IRQ context (PS/2 keyboard handler),
 * so readers always see a consistent snapshot thanks to a spinlock.
 */

#define KOBJ_KBD_MAX_KEYS  16   /* max simultaneous keys reported */

typedef struct {
    UINT8  Scancodes[KOBJ_KBD_MAX_KEYS]; /* currently pressed scancodes */
    UINT8  KeyCount;                      /* how many are valid */
    UINT8  Modifiers;                     /* MOD_SHIFT | MOD_CTRL | ... */
    UINT8  _pad;
    UINT64 UpdateCount;                   /* bumped on every key event */
} KObjKeyboardState;

/* Lifecycle. Call once, after KObjInit() and Ps2KeyboardInit(). */
VOID  KObjInitKeyboard(VOID);

/* Returns the KObj* of \Device\Keyboard (refcount+1, or NULLPTR). */
KObj *KObjGetKeyboard(VOID);

/* Snapshot the current state into *Out. Safe from any context. */
VOID  KObjKeyboardSnapshot(KObjKeyboardState *Out);
