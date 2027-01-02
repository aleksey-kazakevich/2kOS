#pragma once

#include <Task/Task.h>
#include <KObj/KObj.h>
#include <SpinLock.h>
#include <Types.h>
#include <List.h>

#define INPUT_BUFFER_SLOTS   256   /* must be power of 2 */
#define INPUT_BUFFER_MASK    (INPUT_BUFFER_SLOTS - 1)

/* Device types */
#define INPUT_DEV_KEYBOARD   0x01
#define INPUT_DEV_MOUSE      0x02
#define INPUT_DEV_TOUCH      0x04   /* reserved */

/* Event types */
#define INPUT_EVENT_KEY_DOWN    0x10
#define INPUT_EVENT_KEY_UP      0x11
#define INPUT_EVENT_KEY_REPEAT  0x12
#define INPUT_EVENT_MOUSE_MOVE  0x20
#define INPUT_EVENT_MOUSE_DOWN  0x21
#define INPUT_EVENT_MOUSE_UP    0x22
#define INPUT_EVENT_MOUSE_WHEEL 0x23

/* Subscription flags (for sys_input_subscribe) */
#define INPUT_NOTIFY_NONE     0x00
#define INPUT_NOTIFY_WAKEUP   0x01   /* TaskWakeup subscribers */
#define INPUT_NOTIFY_SIGNAL   0x02   /* send SIGIO (29) to owner task */

typedef struct InputEvent {
    UINT8  Device;       /* INPUT_DEV_* */
    UINT8  Type;         /* INPUT_EVENT_* */
    UINT8  KeyCode;      /* scancode or button bitmask */
    UINT8  Modifiers;    /* MOD_SHIFT|MOD_CTRL|... */
    INT32  X, Y;         /* mouse: absolute/relative coords */
    INT32  Delta;        /* mouse wheel: +1/-1 */
    UINT64 Timestamp;    /* TimerTicks() */
    UINT32 Padding;      /* 64-bit aligned */
} InputEvent;

/* Subscriber entry — one per subscription */
typedef struct InputSubscriber {
    ListHead  Node;
    Task     *Task;          /* owner task */
    UINT32    DeviceMask;    /* which devices */
    UINT32    Flags;         /* NOTIFY_WAKEUP | NOTIFY_SIGNAL */
    INT       SignalNumber;  /* if SIGNAL: which signal (default 29) */
} InputSubscriber;

/* The buffer itself */
typedef struct InputBuffer {
    InputEvent  Slots[INPUT_BUFFER_SLOTS];
    VOLATILE UINT32 Head;    /* producer (IRQ) */
    VOLATILE UINT32 Tail;    /* consumer (user read) */
    VOLATILE UINT32 Count;   /* for diagnostics */
    SpinLock    Lock;        /* protects Subscribers list */
    ListHead    Subscribers; /* InputSubscriber* */
    UINT32      DroppedCount;/* events lost when full */
} InputBuffer;

/* Public API (called from drivers) */
INT  InputBufferInit(VOID);
BOOL InputBufferPush(CONST InputEvent *Ev);  /* TRUE if accepted */

/* KObj integration */
VOID KObjInitInputBuffer(VOID);
KObj *KObjGetInputBuffer(VOID);

/* Subscription API (called from syscall handler) */
INT  InputSubscribe(UINT32 DeviceMask, UINT32 Flags);
VOID InputUnsubscribeAllForTask(Task *T);