#include <Drivers/Ps2/Ps2Keyboard.h>
#include <Mem/Allocator.h>
#include <KObj/Keyboard.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SpinLock.h>
#include <Basecon.h>
#include <Return.h>

typedef struct {
    KObjKeyboardState State;
    SpinLock          Lock;
} KeyboardPriv;

STATIC KObj        *GKbdObj  = NULLPTR;
STATIC KeyboardPriv *GKbdPriv = NULLPTR;
STATIC BOOL         GKbdInitDone = FALSE;

/* ---- Internal: called from PS/2 keyboard callback (IRQ context) ---- */
STATIC VOID KbdStateUpdate(KeyEvent *Event, VOID *UserData) {
    (VOID)UserData;
    if (!Event || !GKbdPriv) return;

    UINTPTR F = SpinLockAcquireIrq(&GKbdPriv->Lock);

    UINT8 Sc = Event->RawScanCode;
    BOOL  Pressed = (Event->State == KEY_STATE_PRESSED);

    if (Pressed) {
        /* Add scancode if not already present */
        BOOL Found = FALSE;
        for (UINT8 I = 0; I < GKbdPriv->State.KeyCount; I++) {
            if (GKbdPriv->State.Scancodes[I] == Sc) {
                Found = TRUE;
                break;
            }
        }
        if (!Found && GKbdPriv->State.KeyCount < KOBJ_KBD_MAX_KEYS) {
            GKbdPriv->State.Scancodes[GKbdPriv->State.KeyCount++] = Sc;
        }
    } else {
        /* Remove scancode */
        for (UINT8 I = 0; I < GKbdPriv->State.KeyCount; I++) {
            if (GKbdPriv->State.Scancodes[I] == Sc) {
                GKbdPriv->State.Scancodes[I] =
                    GKbdPriv->State.Scancodes[GKbdPriv->State.KeyCount - 1];
                GKbdPriv->State.KeyCount--;
                break;
            }
        }
    }

    GKbdPriv->State.Modifiers = Event->Modifiers;
    GKbdPriv->State.UpdateCount++;

    SpinLockReleaseIrq(&GKbdPriv->Lock, F);
}

/* ---- KObj operations ---- */
STATIC INT KeyboardReadOp(KObj *Obj, UINT64 Off, VOID *Buf,
                          UINT32 Size, UINT32 *Read) {
    (VOID)Obj;
    (VOID)Off;
    if (!Buf || !Read) return INCORRECT_VALUE;
    if (!GKbdPriv) return DEVICE_INVALID;

    KObjKeyboardState Snap;
    KObjKeyboardSnapshot(&Snap);

    UINT32 Want = (Size > (UINT32)sizeof(Snap)) ? (UINT32)sizeof(Snap) : Size;
    MemCpy(Buf, &Snap, Want);
    *Read = Want;
    return SUCCESS;
}

STATIC INT KeyboardWriteOp(KObj *Obj, UINT64 Off, CONST VOID *Buf,
                           UINT32 Size, UINT32 *Written) {
    (VOID)Obj; (VOID)Off; (VOID)Buf; (VOID)Size;
    if (Written) *Written = 0;
    return NOT_SUPPORTED;   /* keyboard state is read-only from user-space */
}

STATIC VOID KeyboardDestroyOp(KObj *Obj) {
    (VOID)Obj;
    if (GKbdPriv) {
        Ps2KeyboardUnsubscribe(KbdStateUpdate);
        MemoryFree(GKbdPriv);
        GKbdPriv = NULLPTR;
    }
    GKbdObj = NULLPTR;
}

STATIC KObjOperations GKeyboardOps = {
    .Read    = KeyboardReadOp,
    .Write   = KeyboardWriteOp,
    .Destroy = KeyboardDestroyOp,
};

/* ---- Public API ---- */
STATIC KObj *EnsureDeviceDir(VOID) {
    KObj *Dev = KObjFindByPath("\\Device");
    if (!Dev) {
        Dev = KObjCreate(KObjGetRoot(), "Device",
                         KOBJ_TYPE_DIRECTORY, NULLPTR, NULLPTR);
    }
    return Dev;
}

VOID KObjInitKeyboard(VOID) {
    if (GKbdInitDone) return;

    GKbdPriv = (KeyboardPriv *)MemoryAllocate(sizeof(KeyboardPriv));
    if (!GKbdPriv) {
        BaseconPrintf(BASECON_TYPE_ERROR, "keyboard: cannot alloc priv\n");
        return;
    }
    MemSet(GKbdPriv, 0, sizeof(*GKbdPriv));
    SpinLockInit(&GKbdPriv->Lock);

    /* Subscribe to keyboard events */
    if (Ps2KeyboardSubscribe(KbdStateUpdate, NULLPTR) != SUCCESS) {
        BaseconPrintf(BASECON_TYPE_ERROR, "keyboard: cannot subscribe to PS/2 kbd\n");
        MemoryFree(GKbdPriv);
        GKbdPriv = NULLPTR;
        return;
    }

    KObj *DevDir = EnsureDeviceDir();
    if (!DevDir) {
        BaseconPrintf(BASECON_TYPE_ERROR, "keyboard: cannot create \\Device\n");
        Ps2KeyboardUnsubscribe(KbdStateUpdate);
        MemoryFree(GKbdPriv);
        GKbdPriv = NULLPTR;
        return;
    }

    GKbdObj = KObjCreate(DevDir, "Keyboard", KOBJ_TYPE_UNKNOWN,
                         &GKeyboardOps, GKbdPriv);
    KObjUnref(DevDir);

    if (!GKbdObj) {
        BaseconPrintf(BASECON_TYPE_ERROR, "keyboard: cannot create \\Device\\Keyboard\n");
        Ps2KeyboardUnsubscribe(KbdStateUpdate);
        MemoryFree(GKbdPriv);
        GKbdPriv = NULLPTR;
        return;
    }

    GKbdObj->Access = KOBJ_ACCESS_READ;   /* user-space may only read */
    GKbdInitDone = TRUE;
    StdOutPrintf("kobj: \\Device\\Keyboard registered\n");
}

KObj *KObjGetKeyboard(VOID) {
    if (!GKbdObj) return NULLPTR;
    KObjRef(GKbdObj);
    return GKbdObj;
}

VOID KObjKeyboardSnapshot(KObjKeyboardState *Out) {
    if (!Out || !GKbdPriv) return;
    UINTPTR F = SpinLockAcquireIrq(&GKbdPriv->Lock);
    *Out = GKbdPriv->State;
    SpinLockReleaseIrq(&GKbdPriv->Lock, F);
}
