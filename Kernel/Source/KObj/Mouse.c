#include <Mem/Allocator.h>
#include <KObj/Mouse.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SpinLock.h>
#include <Basecon.h>
#include <Return.h>

typedef struct {
    KObjMouseState State;
    SpinLock       Lock;
    UINT64         UpdateCount;
} MousePriv;

STATIC KObj      *GMouseObj = NULLPTR;
STATIC MousePriv *GMousePriv = NULLPTR;
STATIC BOOL       GMouseInitDone = FALSE;

/* ============================================================================
* KObj operations
* ========================================================================== */
STATIC INT MouseReadOp(KObj *Obj, UINT64 Off, VOID *Buf,
                       UINT32 Size, UINT32 *Read) {
    (VOID)Obj;
    (VOID)Off;   /* we always return the current snapshot from byte 0 */
    if (!Buf || !Read) return INCORRECT_VALUE;
    if (!GMousePriv) return DEVICE_INVALID;

    KObjMouseState Snap;
    KObjMouseSnapshot(&Snap);

    UINT32 Want = (Size > (UINT32)sizeof(Snap)) ? (UINT32)sizeof(Snap) : Size;
    MemCpy(Buf, &Snap, Want);
    *Read = Want;
    return SUCCESS;
}

STATIC INT MouseWriteOp(KObj *Obj, UINT64 Off, CONST VOID *Buf,
                        UINT32 Size, UINT32 *Written) {
    (VOID)Obj; (VOID)Off; (VOID)Buf; (VOID)Size;
    if (Written) *Written = 0;
    return NOT_SUPPORTED;   /* mouse state is read-only from user-space */
}

STATIC VOID MouseDestroyOp(KObj *Obj) {
    (VOID)Obj;
    if (GMousePriv) {
        MemoryFree(GMousePriv);
        GMousePriv = NULLPTR;
    }
    GMouseObj = NULLPTR;
}

STATIC KObjOperations GMouseOps = {
    .Read    = MouseReadOp,
    .Write   = MouseWriteOp,
    .Destroy = MouseDestroyOp,
};

/* ============================================================================
* Public API
* ========================================================================== */
STATIC KObj *EnsureDeviceDir(VOID) {
    KObj *Dev = KObjFindByPath("\\Device");
    if (!Dev) {
        Dev = KObjCreate(KObjGetRoot(), "Device",
                         KOBJ_TYPE_DIRECTORY, NULLPTR, NULLPTR);
    }
    return Dev;
}

VOID KObjInitMouse(VOID) {
    if (GMouseInitDone) return;

    MousePriv *Priv = (MousePriv *)MemoryAllocate(sizeof(MousePriv));
    if (!Priv) {
        BaseconPrintf(BASECON_TYPE_ERROR, "mouse: cannot alloc priv\n");
        return;
    }
    MemSet(Priv, 0, sizeof(*Priv));
    SpinLockInit(&Priv->Lock);
    GMousePriv = Priv;

    KObj *DevDir = EnsureDeviceDir();
    if (!DevDir) {
        BaseconPrintf(BASECON_TYPE_ERROR, "mouse: cannot create \\Device\n");
        MemoryFree(Priv);
        GMousePriv = NULLPTR;
        return;
    }

    GMouseObj = KObjCreate(DevDir, "Mouse", KOBJ_TYPE_UNKNOWN,
                           &GMouseOps, Priv);
    KObjUnref(DevDir);
    if (!GMouseObj) {
        BaseconPrintf(BASECON_TYPE_ERROR, "mouse: cannot create \\Device\\Mouse\n");
        MemoryFree(Priv);
        GMousePriv = NULLPTR;
        return;
    }
    GMouseObj->Access = KOBJ_ACCESS_READ;   /* user-space may only read */

    GMouseInitDone = TRUE;
    StdOutPrintf("kobj: \\Device\\Mouse registered\n");
}

KObj *KObjGetMouse(VOID) {
    if (!GMouseObj) return NULLPTR;
    KObjRef(GMouseObj);
    return GMouseObj;
}

VOID KObjMouseSnapshot(KObjMouseState *Out) {
    if (!Out || !GMousePriv) return;
    UINTPTR F = SpinLockAcquireIrq(&GMousePriv->Lock);
    *Out = GMousePriv->State;
    SpinLockReleaseIrq(&GMousePriv->Lock, F);
}

VOID KObjMouseUpdate(INT32 X, INT32 Y,
                     BOOL Left, BOOL Right, BOOL Middle,
                     BOOL Btn4, BOOL Btn5,
                     UINT32 ScreenW, UINT32 ScreenH) {
    if (!GMousePriv) return;
    UINTPTR F = SpinLockAcquireIrq(&GMousePriv->Lock);
    GMousePriv->State.X            = X;
    GMousePriv->State.Y            = Y;
    GMousePriv->State.LeftButton   = Left;
    GMousePriv->State.RightButton  = Right;
    GMousePriv->State.MiddleButton = Middle;
    GMousePriv->State.Button4      = Btn4;
    GMousePriv->State.Button5      = Btn5;
    GMousePriv->State.ScreenWidth  = ScreenW;
    GMousePriv->State.ScreenHeight = ScreenH;
    GMousePriv->UpdateCount        = ++GMousePriv->UpdateCount;
    SpinLockReleaseIrq(&GMousePriv->Lock, F);
}