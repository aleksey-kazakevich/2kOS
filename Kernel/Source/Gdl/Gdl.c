#include <Mem/Allocator.h>
#include <FontAccess.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Lib/StdIo.h>
#include <Rgb.h>
#include <Gdl.h>

/* ============================================================================
 * Global state
 * ========================================================================== */

ListHead           GGdlDevices;
STATIC UINT32      GGdlDeviceCount = 0;
SpinLock           GGdlLock;
STATIC BOOL        GGdlInitialized = FALSE;

GdlDevice          *GPrimaryDevice = NULLPTR;

/*
 * Compose scratch buffer. Grown on demand, reused.
 *
 * Guarded by GComposeLock (mutex), NOT by PresentLock, because the
 * compose buffer is shared across all devices and only one Present
 * can run at a time system-wide. If a second device is ever added
 * and presents concurrently, PresentLock per device is not enough
 * to serialize the compose buffer; we still need GComposeLock.
 */
STATIC UINT32     *GComposeBuf = NULLPTR;
STATIC UINT32      GComposeCap = 0;
STATIC Mutex       GComposeLock;

#define W95_BTNFACE      0xFFC0C0C0
#define W95_BTNHILIGHT   0xFFFFFFFF
#define W95_BTNSHADOW    0xFF808080
#define W95_BTNDARK      0xFF404040
#define W95_BTNTEXT      0xFF000000
#define W95_WINDOW       0xFFFFFFFF
#define W95_WINDOWTEXT   0xFF000000
#define W95_HIGHLIGHT    0xFF000080
#define W95_HILIGHTTEXT  0xFFFFFFFF

/* ============================================================================
 * Init
 * ========================================================================== */

VOID GdlInit(VOID) {
    if (GGdlInitialized) return;
    ListInit(&GGdlDevices);
    SpinLockInit(&GGdlLock);
    GGdlDeviceCount = 0;
    GPrimaryDevice = NULLPTR;
    GComposeBuf = NULLPTR;
    GComposeCap = 0;
    MutexInit(&GComposeLock, "gdl-compose");
    GGdlInitialized = TRUE;
}

BOOL GdlIsInitialized(VOID) { return GGdlInitialized; }

/* ============================================================================
 * Dirty tracking (per layer, short spinlock)
 * ========================================================================== */

STATIC INLINE VOID GdlClipRect(CONST GdlLayer *L,
                                INT32 *X0, INT32 *Y0, INT32 *X1, INT32 *Y1) {
    if (*X0 < 0) *X0 = 0;
    if (*Y0 < 0) *Y0 = 0;
    if (*X1 > (INT32)L->Mode.Width)  *X1 = (INT32)L->Mode.Width;
    if (*Y1 > (INT32)L->Mode.Height) *Y1 = (INT32)L->Mode.Height;
    if (*X0 >= *X1 || *Y0 >= *Y1) {
        *X0 = *Y0 = *X1 = *Y1 = 0;
    }
}

VOID GdlMarkDirty(GdlLayer *L, INT32 X, INT32 Y, UINT32 W, UINT32 H) {
    if (!L) return;
    INT32 X0 = X, Y0 = Y, X1 = X + (INT32)W, Y1 = Y + (INT32)H;
    GdlClipRect(L, &X0, &Y0, &X1, &Y1);
    if (X0 >= X1 || Y0 >= Y1) return;

    UINTPTR F = SpinLockAcquireIrq(&L->DirtyLock);
    if (L->DirtyFull) {
        SpinLockReleaseIrq(&L->DirtyLock, F);
        return;
    }
    for (UINT32 I = 0; I < L->DirtyCount; I++) {
        if (!(X1 < L->Dirty[I].X0 || X0 > L->Dirty[I].X1 ||
              Y1 < L->Dirty[I].Y0 || Y0 > L->Dirty[I].Y1)) {
            if (X0 < L->Dirty[I].X0) L->Dirty[I].X0 = X0;
            if (Y0 < L->Dirty[I].Y0) L->Dirty[I].Y0 = Y0;
            if (X1 > L->Dirty[I].X1) L->Dirty[I].X1 = X1;
            if (Y1 > L->Dirty[I].Y1) L->Dirty[I].Y1 = Y1;
            SpinLockReleaseIrq(&L->DirtyLock, F);
            return;
        }
    }
    if (L->DirtyCount < GDL_MAX_DIRTY_RECTS) {
        L->Dirty[L->DirtyCount].X0 = X0;
        L->Dirty[L->DirtyCount].Y0 = Y0;
        L->Dirty[L->DirtyCount].X1 = X1;
        L->Dirty[L->DirtyCount].Y1 = Y1;
        L->DirtyCount++;
    } else {
        L->DirtyFull = TRUE;
    }
    SpinLockReleaseIrq(&L->DirtyLock, F);
}

VOID GdlMarkFullDirty(GdlLayer *L) {
    if (!L) return;
    UINTPTR F = SpinLockAcquireIrq(&L->DirtyLock);
    L->DirtyFull = TRUE;
    L->DirtyCount = 0;
    SpinLockReleaseIrq(&L->DirtyLock, F);
}

INT GdlSetLayerPosition(GdlLayer *L, INT32 X, INT32 Y) {
    if (!L || !L->Device) return NO_OBJECT;
    L->PosX = X;
    L->PosY = Y;
    GdlMarkFullDirty(L);
    return SUCCESS;
}

/* ============================================================================
 * Bounding box collection
 *
 * Walks every layer, drains its Dirty[] into a single bounding box,
 * and clears the per-layer dirty state. Called only from GdlPresent,
 * before taking PresentLock. Protected against concurrent draw calls
 * by L->DirtyLock per layer.
 * ========================================================================== */

typedef struct {
    INT32  X0, Y0, X1, Y1;
    BOOL   Full;
    BOOL   Any;
} GdlBBox;

STATIC VOID GdlBBoxInit(GdlBBox *B) {
    B->X0 = B->Y0 = 0x7FFFFFFF;
    B->X1 = B->Y1 = -1;
    B->Full = FALSE;
    B->Any = FALSE;
}

STATIC INLINE VOID GdlBBoxExpand(GdlBBox *B, INT32 X0, INT32 Y0,
                                 INT32 X1, INT32 Y1) {
    if (B->Full) return;
    if (X0 < B->X0) B->X0 = X0;
    if (Y0 < B->Y0) B->Y0 = Y0;
    if (X1 > B->X1) B->X1 = X1;
    if (Y1 > B->Y1) B->Y1 = Y1;
    B->Any = TRUE;
}

STATIC VOID GdlCollectDirty(GdlDevice *Dev, GdlBBox *B, BOOL FullRedraw) {
    if (FullRedraw) {
        B->Full = TRUE;
        B->Any = TRUE;
        for (UINT32 Li = 0; Li < Dev->LayerCount; Li++) {
            GdlLayer *L = &Dev->Layers[Li];
            if (!L->Device) continue;
            UINTPTR F = SpinLockAcquireIrq(&L->DirtyLock);
            L->DirtyFull = FALSE;
            L->DirtyCount = 0;
            SpinLockReleaseIrq(&L->DirtyLock, F);
        }
        return;
    }

    for (UINT32 Li = 0; Li < Dev->LayerCount; Li++) {
        GdlLayer *L = &Dev->Layers[Li];
        if (!L->Device || !L->Enabled) continue;

        UINTPTR F = SpinLockAcquireIrq(&L->DirtyLock);
        if (L->DirtyFull) {
            B->Full = TRUE;
            B->Any = TRUE;
            L->DirtyFull = FALSE;
            L->DirtyCount = 0;
            SpinLockReleaseIrq(&L->DirtyLock, F);
            continue;
        }
        for (UINT32 I = 0; I < L->DirtyCount; I++) {
            GdlBBoxExpand(B, L->Dirty[I].X0, L->Dirty[I].Y0,
                             L->Dirty[I].X1, L->Dirty[I].Y1);
        }
        L->DirtyCount = 0;
        SpinLockReleaseIrq(&L->DirtyLock, F);
    }
}

/* ============================================================================
 * Alpha blend + flatten
 * ========================================================================== */

STATIC INLINE UINT32 GdlFastDiv255(UINT32 X) {
    return (X + 1 + (X >> 8)) >> 8;
}

STATIC INLINE UINT32 GdlBlendPixel(UINT32 Dst, UINT32 Src) {
    UINT32 Sa = (Src >> 24) & 0xFF;
    if (Sa == 0)   return Dst;
    if (Sa == 255) return Src;
    UINT32 Da = (Dst >> 24) & 0xFF;
    if (Da == 0)   return Src;

    UINT32 Sr = (Src >> 16) & 0xFF;
    UINT32 Sg = (Src >>  8) & 0xFF;
    UINT32 Sb =  Src        & 0xFF;
    UINT32 Dr = (Dst >> 16) & 0xFF;
    UINT32 Dg = (Dst >>  8) & 0xFF;
    UINT32 Db =  Dst        & 0xFF;
    UINT32 Inv = 255 - Sa;

    UINT32 R = GdlFastDiv255(Sr * Sa + Dr * Inv + 127);
    UINT32 G = GdlFastDiv255(Sg * Sa + Dg * Inv + 127);
    UINT32 B = GdlFastDiv255(Sb * Sa + Db * Inv + 127);
    return (0xFFu << 24) | (R << 16) | (G << 8) | B;
}

/*
 * Flatten the layers into Out (a W x H ARGB buffer) for the
 * rectangle (X0,Y0)-(X1,Y1). Layers are composed bottom-up: root,
 * then 1..N-1, then cursor.
 *
 * Reads layer buffers without locks. The caller holds
 * Dev->PresentLock, which prevents GdlDeleteLayer from freeing any
 * layer buffer during composition. Draw calls writing to layer
 * buffers concurrently are allowed; the composite may see a torn
 * pixel, and the next Present will pick up the change because the
 * draw call marked the rectangle dirty.
 */
STATIC VOID GdlFlattenRect(GdlDevice *Dev,
                            INT32 X0, INT32 Y0, INT32 X1, INT32 Y1,
                            UINT32 *Out) {
    UINT32 W = (UINT32)(X1 - X0);
    UINT32 H = (UINT32)(Y1 - Y0);
    if (W == 0 || H == 0) return;

    GdlLayer *Root = &Dev->Layers[0];
    if (!Root->Device || !Root->Buffer) {
        MemSet(Out, 0, (USIZE)W * H * sizeof(UINT32));
        return;
    }

    UINT32 RootStride = Root->Mode.Pitch / 4;
    if (RootStride == 0) RootStride = Root->Mode.Width;

    for (UINT32 Row = 0; Row < H; Row++) {
        CONST UINT32 *Src = Root->Buffer
            + (USIZE)((UINT32)Y0 + Row) * RootStride
            + (UINT32)X0;
        MemCpy(Out + (USIZE)Row * W, Src, (USIZE)W * sizeof(UINT32));
    }

    GdlLayer *Sorted[GDL_MAX_LAYERS];
    UINT32 SortCount = 0;
    for (UINT32 Li = 1; Li < Dev->LayerCount; Li++) {
        GdlLayer *L = &Dev->Layers[Li];
        if (!L->Device || !L->Enabled || !L->Buffer) continue;
        if (L->IsCursorLayer) continue;
        Sorted[SortCount++] = L;
    }

    for (UINT32 I = 1; I < SortCount; I++) {
        GdlLayer *Key = Sorted[I];
        INT32 KeyZ = Key->ZIndex;
        INT32 J = (INT32)I - 1;
        while (J >= 0 && Sorted[J]->ZIndex > KeyZ) {
            Sorted[J + 1] = Sorted[J];
            J--;
        }
        Sorted[J + 1] = Key;
    }

    for (UINT32 Si = 0; Si < SortCount; Si++) {
        GdlLayer *L = Sorted[Si];
        UINT32 Lw = L->Mode.Width;
        UINT32 Lh = L->Mode.Height;
        UINT32 Lstride = L->Mode.Pitch / 4;
        if (Lstride == 0) Lstride = Lw;
        INT32 LayerOffX = L->PosX;
        INT32 LayerOffY = L->PosY;
        for (UINT32 Dy = 0; Dy < H; Dy++) {
            INT32 Sy = Y0 + (INT32)Dy - LayerOffY;
            if (Sy < 0 || Sy >= (INT32)Lh) continue;
            UINT32 *SrcRow = L->Buffer + (UINT32)Sy * Lstride;
            UINT32 *DstRow = Out + (USIZE)Dy * W;
            for (UINT32 Dx = 0; Dx < W; Dx++) {
                INT32 Sx = X0 + (INT32)Dx - LayerOffX;
                if (Sx < 0 || Sx >= (INT32)Lw) continue;
                UINT32 Px = SrcRow[Sx];
                if ((Px >> 24) == 0) continue; 
                DstRow[Dx] = GdlBlendPixel(DstRow[Dx], Px);
            }
        }
    }

    GdlLayer *Cur = &Dev->Layers[GDL_CURSOR_LAYER_INDEX];
    if (Cur->Device && Cur->Enabled && Cur->Buffer && Cur->CursorVisible) {
        INT32 CurX = Cur->LastCursorX;
        INT32 CurY = Cur->LastCursorY;
        UINT32 CurW = (UINT32)Cur->CursorW;
        UINT32 CurH = (UINT32)Cur->CursorH;
        if (CurW && CurH) {
            INT32 Ix0 = X0 > CurX ? X0 : CurX;
            INT32 Iy0 = Y0 > CurY ? Y0 : CurY;
            INT32 Ix1 = X1 < (INT32)(CurX + (INT32)CurW)
                        ? X1 : (INT32)(CurX + (INT32)CurW);
            INT32 Iy1 = Y1 < (INT32)(CurY + (INT32)CurH)
                        ? Y1 : (INT32)(CurY + (INT32)CurH);
            if (Ix0 < Ix1 && Iy0 < Iy1) {
                UINT32 Cstride = Cur->Mode.Pitch / 4;
                if (Cstride == 0) Cstride = Cur->Mode.Width;
                for (INT32 Row = Iy0; Row < Iy1; Row++) {
                    CONST UINT32 *SrcRow = Cur->Buffer
                        + (UINT32)Row * Cstride + (UINT32)CurX;
                    UINT32 *DstRow = Out + (USIZE)(Row - Y0) * W
                                        + (UINT32)(Ix0 - X0);
                    INT32 ColStart = Ix0 - CurX;
                    INT32 ColEnd   = Ix1 - CurX;
                    for (INT32 C = ColStart; C < ColEnd; C++) {
                        UINT32 Px = SrcRow[C];
                        if (Px == 0) continue;
                        DstRow[C - ColStart] =
                            GdlBlendPixel(DstRow[C - ColStart], Px);
                    }
                }
            }
        }
    }
}

/* ============================================================================
 * Compose buffer
 * ========================================================================== */

STATIC INT GdlEnsureComposeBuf(UINT32 NeedPixels) {
    if (GComposeCap >= NeedPixels && GComposeBuf) return SUCCESS;
    UINT32 NewCap = NeedPixels < 65536 ? 65536 : NeedPixels;
    UINT32 *NewBuf = (UINT32 *)MemoryAllocate((USIZE)NewCap * sizeof(UINT32));
    if (!NewBuf) return NO_MEMORY;
    if (GComposeBuf) MemoryFree(GComposeBuf);
    GComposeBuf = NewBuf;
    GComposeCap = NewCap;
    return SUCCESS;
}

INT GdlAllocLayerSlot(GdlDevice *Dev) {
    if (!Dev) return -1;
    for (UINT32 I = 1; I < GDL_MAX_LAYERS - 1; I++) {
        if (!Dev->Layers[I].Device) return (INT)I;
    }
    return -1;
}

INT GdlSetLayerZIndex(GdlLayer *L, INT32 Z) {
    if (!L || !L->Device) return NO_OBJECT;
    L->ZIndex = Z;
    GdlMarkFullDirty(L);
    return SUCCESS;
}

INT GdlResizeLayer(GdlLayer *L, UINT32 W, UINT32 H) {
    if (!L || !L->Device) return NO_OBJECT;
    if (W == 0 || H == 0) return INCORRECT_VALUE;
    if (W == L->Mode.Width && H == L->Mode.Height) return SUCCESS;
    
    if (L->OwnBuffer && L->Buffer) {
        MemoryFree(L->Buffer);
        L->Buffer = NULLPTR;
    }
    
    USIZE Sz = (USIZE)H * (USIZE)W * sizeof(UINT32);
    L->Buffer = (UINT32 *)MemoryAllocate(Sz);
	MemSet(L->Buffer, 0, Sz);
    if (!L->Buffer) return NO_MEMORY;
    
    UINT32 *Buf = L->Buffer;
    USIZE Count = Sz / 4;
    for (USIZE I = 0; I < Count; I++) {
        Buf[I] = 0xFFFFFFFFu;
    }
    
    L->OwnBuffer = TRUE;
    L->Mode.Width  = W;
    L->Mode.Height = H;
    L->Mode.Pitch  = W * sizeof(UINT32);
    GdlMarkFullDirty(L);
    return SUCCESS;
}

/* ============================================================================
 * Present
 *
 * Lock order: PresentLock (per device) -> GComposeLock (global).
 * Nothing inside the compositor takes either lock again.
 *
 * We do NOT hold PresentLock across the whole flatten+write on the
 * fast path where the bounding box is empty — we return before
 * taking it.
 * ========================================================================== */

INT GdlPresent(BOOL FullRedraw) {
    if (!GGdlInitialized) RETURN(NOT_READY);

    GdlDevice *Dev = GPrimaryDevice;
    if (!Dev) RETURN(NO_OBJECT);

    GdlLayer *Root = &Dev->Layers[0];
    if (!Root->Device || !Root->Buffer) RETURN(DEVICE_INVALID);

    GdlBBox B;
    GdlBBoxInit(&B);
    GdlCollectDirty(Dev, &B, FullRedraw);

    if (!B.Any) {
        RETURN(SUCCESS);
    }

    INT32 X0 = B.Full ? 0 : B.X0;
    INT32 Y0 = B.Full ? 0 : B.Y0;
    INT32 X1 = B.Full ? (INT32)Dev->Mode.Width  : B.X1;
    INT32 Y1 = B.Full ? (INT32)Dev->Mode.Height : B.Y1;
    if (X0 < 0) X0 = 0;
    if (Y0 < 0) Y0 = 0;
    if (X1 > (INT32)Dev->Mode.Width)  X1 = (INT32)Dev->Mode.Width;
    if (Y1 > (INT32)Dev->Mode.Height) Y1 = (INT32)Dev->Mode.Height;
    if (X0 >= X1 || Y0 >= Y1) RETURN(SUCCESS);

    UINT32 W = (UINT32)(X1 - X0);
    UINT32 H = (UINT32)(Y1 - Y0);

    MutexLock(&Dev->PresentLock);

    MutexLock(&GComposeLock);
    INT Rc = GdlEnsureComposeBuf(W * H);
    if (Rc != SUCCESS) {
        MutexUnlock(&GComposeLock);
        MutexUnlock(&Dev->PresentLock);
        RETURN(Rc);
    }

    GdlFlattenRect(Dev, X0, Y0, X1, Y1, GComposeBuf);

    /* Copy compose buffer into the device's out buffer. The out
     * buffer is the authoritative image; Ops->Present will push it
     * to hardware (or, for SoftFB, memcpy it to the scanout). */
    if (Dev->OutBuffer) {
        UINT32 OutStride = Dev->Mode.Pitch / 4;
        if (OutStride == 0) OutStride = Dev->Mode.Width;
        for (UINT32 Row = 0; Row < H; Row++) {
            UINT32 *Dst = Dev->OutBuffer
                + (USIZE)((UINT32)Y0 + Row) * OutStride + (UINT32)X0;
            MemCpy(Dst, GComposeBuf + (USIZE)Row * W,
                   (USIZE)W * sizeof(UINT32));
        }
    }

    MutexUnlock(&GComposeLock);

    /* Record last present rect for drivers that only redraw the
     * dirty region (SoftFB uses this). */
    Dev->LastPresentX0 = X0;
    Dev->LastPresentY0 = Y0;
    Dev->LastPresentX1 = X1;
    Dev->LastPresentY1 = Y1;
    Dev->LastPresentFull = B.Full;

    if (Dev->Ops && Dev->Ops->Present) {
        INT Dr = Dev->Ops->Present(&Dev->Layers[0], B.Full);
        if (Dr != SUCCESS) {
            MutexUnlock(&Dev->PresentLock);
            RETURN(Dr);
        }
    }

    MutexUnlock(&Dev->PresentLock);
    RETURN(SUCCESS);
}

INT GdlPresentLayer(GdlLayer *Layer, BOOL FullRedraw) {
    if (!Layer) RETURN(NO_OBJECT);
    if (Layer->Device != GPrimaryDevice) RETURN(NOT_SUPPORTED);
    return GdlPresent(FullRedraw);
}

/* ============================================================================
 * Device registration / selection
 * ========================================================================== */

STATIC GdlDevice *GdlPickBestLocked(VOID) {
    GdlDevice *Best = NULLPTR;
    ListHead *Pos;
    ListForEach(Pos, &GGdlDevices) {
        GdlDevice *D = ListEntry(Pos, GdlDevice, Node);
        if (!D->Layers[0].Device) continue;
        if (!Best || D->Priority > Best->Priority) Best = D;
    }
    return Best;
}

INT GdlRegisterDevice(CONST CHAR *Name, CONST GdlMode *Mode,
                      UINT32 Flags, GdlOps *Ops, VOID *Private) {
    if (!Name || !Mode || !Ops || !Ops->FillRect || !Ops->Blit) {
        RETURN(INCORRECT_VALUE);
    }
    if (!GGdlInitialized) RETURN(NOT_READY);
    if (GGdlDeviceCount >= GDL_MAX_DEVICES) RETURN(NO_MEMORY);
    if (Mode->Width == 0 || Mode->Height == 0) RETURN(INCORRECT_VALUE);
    if (Mode->BytesPerPixel == 0) RETURN(INCORRECT_VALUE);

    GdlDevice *Dev = (GdlDevice *)MemoryAllocate(sizeof(GdlDevice));
    if (!Dev) RETURN(NO_MEMORY);
    MemSet(Dev, 0, sizeof(*Dev));

    Dev->Priority = GDL_PRIO_DEFAULT;
    StrnCpy(Dev->Name, Name, GDL_NAME_MAX - 1);
    Dev->Flags   = Flags;
    Dev->Mode    = *Mode;
    Dev->Ops     = Ops;
    Dev->Private = Private;
    MutexInit(&Dev->PresentLock, "gdl-present");
    SpinLockInit(&Dev->DirtyLock);
    ListInit(&Dev->Node);
    GdlBBoxInit((GdlBBox *)&Dev->PendX0);   /* zero */

    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);
    Dev->Index = GGdlDeviceCount++;
    ListAddTail(&GGdlDevices, &Dev->Node);
    SpinLockReleaseIrq(&GGdlLock, F);

    INT Rc = GdlCreateLayer(Dev, 0, "root");
    if (Rc != SUCCESS) {
        UINTPTR F2 = SpinLockAcquireIrq(&GGdlLock);
        ListDel(&Dev->Node);
        if (GGdlDeviceCount > 0) GGdlDeviceCount--;
        SpinLockReleaseIrq(&GGdlLock, F2);
        MemoryFree(Dev);
        RETURN(Rc);
    }

    {
        UINT32 Stride = Dev->Mode.Pitch / 4;
        if (Stride == 0) Stride = Dev->Mode.Width;
        USIZE OutSz = (USIZE)Dev->Mode.Height * (USIZE)Stride * sizeof(UINT32);
        Dev->OutBuffer = (UINT32 *)MemoryAllocate(OutSz);
        if (!Dev->OutBuffer) {
            GdlDeleteLayer(Dev, 0);
            UINTPTR F2 = SpinLockAcquireIrq(&GGdlLock);
            ListDel(&Dev->Node);
            if (GGdlDeviceCount > 0) GGdlDeviceCount--;
            SpinLockReleaseIrq(&GGdlLock, F2);
            MemoryFree(Dev);
            RETURN(NO_MEMORY);
        }
        MemSet(Dev->OutBuffer, 0, OutSz);
    }

    if (Flags & GDL_FLAG_HW_CURSOR) {
        GdlCreateLayer(Dev, GDL_CURSOR_LAYER_INDEX, "hwcursor");
    }

    F = SpinLockAcquireIrq(&GGdlLock);
    if (!GPrimaryDevice || Dev->Priority > GPrimaryDevice->Priority) {
        GPrimaryDevice = Dev;
    }
    SpinLockReleaseIrq(&GGdlLock, F);

    StdOutPrintf("gdl: registered '%s' (%ux%u, fmt %d, flags 0x%X)\n",
                 Dev->Name, Mode->Width, Mode->Height,
                 (INT)Mode->Format, Flags);
    RETURN(SUCCESS);
}

GdlDevice *GdlFindDevice(CONST CHAR *Name) {
    if (!Name || !GGdlInitialized) return NULLPTR;
    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);
    GdlDevice *R = NULLPTR;
    ListHead *Pos;
    ListForEach(Pos, &GGdlDevices) {
        GdlDevice *D = ListEntry(Pos, GdlDevice, Node);
        if (StrCmp(D->Name, Name) == 0) { R = D; break; }
    }
    SpinLockReleaseIrq(&GGdlLock, F);
    return R;
}

GdlDevice *GdlGetPrimaryDevice(VOID) { return GPrimaryDevice; }

INT GdlUnregisterDevice(GdlDevice *Dev) {
    if (!Dev) RETURN(NO_OBJECT);

    /* Make sure no Present is in flight. */
    MutexLock(&Dev->PresentLock);

    for (UINT32 I = 0; I < Dev->LayerCount; I++) {
        GdlLayer *L = &Dev->Layers[I];
        if (L->OwnBuffer && L->Buffer) {
            MemoryFree(L->Buffer);
            L->Buffer = NULLPTR;
        }
    }
    if (Dev->OutBuffer) {
        MemoryFree(Dev->OutBuffer);
        Dev->OutBuffer = NULLPTR;
    }

    MutexUnlock(&Dev->PresentLock);

    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);
    ListDel(&Dev->Node);
    if (GGdlDeviceCount > 0) GGdlDeviceCount--;
    if (GPrimaryDevice == Dev) {
        GPrimaryDevice = GdlPickBestLocked();
    }
    SpinLockReleaseIrq(&GGdlLock, F);

    MemoryFree(Dev);
    RETURN(SUCCESS);
}

VOID GdlSetDevicePriority(CONST CHAR *Name, UINT32 Priority) {
    if (!Name) return;
    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);
    ListHead *Pos;
    ListForEach(Pos, &GGdlDevices) {
        GdlDevice *D = ListEntry(Pos, GdlDevice, Node);
        if (StrCmp(D->Name, Name) == 0) {
            D->Priority = Priority;
            GdlDevice *Best = GdlPickBestLocked();
            if (Best) GPrimaryDevice = Best;
            SpinLockReleaseIrq(&GGdlLock, F);
            return;
        }
    }
    SpinLockReleaseIrq(&GGdlLock, F);
}

/* ============================================================================
 * Layers
 * ========================================================================== */

INT GdlCreateLayer(GdlDevice *Dev, UINT32 Index, CONST CHAR *Name) {
    if (!Dev || Index >= GDL_MAX_LAYERS) RETURN(INCORRECT_VALUE);
    if (Dev->Layers[Index].Device) RETURN(ALREADY_EXISTS);

    GdlLayer *L = &Dev->Layers[Index];
    MemSet(L, 0, sizeof(*L));

    StrnCpy(L->Name, Name ? Name : "layer", GDL_NAME_MAX - 1);
    L->Index  = Index;
    L->Device = Dev;
    L->Mode   = Dev->Mode;
    L->ZIndex = (INT32)Index;
    L->PosX = 0;
    L->PosY = 0;

    if (Index == GDL_CURSOR_LAYER_INDEX) L->IsCursorLayer = TRUE;

    UINT32 Stride = Dev->Mode.Pitch / 4;
    if (Stride == 0) Stride = Dev->Mode.Width;
    USIZE Sz = (USIZE)Dev->Mode.Height * (USIZE)Stride * sizeof(UINT32);
    L->Buffer = (UINT32 *)MemoryAllocate(Sz);
    if (!L->Buffer) {
        MemSet(L, 0, sizeof(*L));
        RETURN(NO_MEMORY);
    }
    MemSet(L->Buffer, 0, Sz);
    L->OwnBuffer = TRUE;

    if (Index == 0) L->Opaque = TRUE;

    L->Enabled   = TRUE;
    L->DirtyFull = TRUE;
    SpinLockInit(&L->DirtyLock);

    if (Index + 1 > Dev->LayerCount) Dev->LayerCount = Index + 1;
    RETURN(SUCCESS);
}

INT GdlDeleteLayer(GdlDevice *Dev, UINT32 Index) {
    if (!Dev || Index >= GDL_MAX_LAYERS) RETURN(INCORRECT_VALUE);
    GdlLayer *L = &Dev->Layers[Index];
    if (!L->Device) RETURN(NOT_FOUND);

    /* Make sure no Present is compositing from this layer's buffer. */
    MutexLock(&Dev->PresentLock);

    if (L->OwnBuffer && L->Buffer) {
        MemoryFree(L->Buffer);
        L->Buffer = NULLPTR;
    }
    MemSet(L, 0, sizeof(*L));

    MutexUnlock(&Dev->PresentLock);
    return SUCCESS;
}

INT GdlEnableLayer(GdlLayer *L) {
    if (!L) RETURN(NO_OBJECT);
    L->Enabled = TRUE;
    GdlMarkFullDirty(L);
    return SUCCESS;
}

INT GdlDisableLayer(GdlLayer *L) {
    if (!L) RETURN(NO_OBJECT);
    L->Enabled = FALSE;
    GdlMarkFullDirty(L);
    return SUCCESS;
}

GdlLayer *GdlLayerOf(UINT32 Index) {
    GdlDevice *D = GPrimaryDevice;
    if (!D || Index >= GDL_MAX_LAYERS) return NULLPTR;
    GdlLayer *L = &D->Layers[Index];
    if (!L->Device || !L->Buffer) return NULLPTR;
    return L;
}

GdlLayer *GdlGetPrimaryRootLayer(VOID) { return GdlLayerOf(0); }

/* ============================================================================
 * Drawing primitives
 *
 * All of these run without taking PresentLock. They write into the
 * layer's buffer and then mark the affected rectangle dirty under
 * the short layer DirtyLock. The compositor will pick it up on the
 * next GdlPresent.
 *
 * Reentrancy: fill/blit/pixel are safe to call from any thread
 * (kernel thread, IRQ-disabled section, etc.) as long as the layer
 * buffer is alive. The layer buffer is freed only under
 * Dev->PresentLock, and a thread that calls FillRect holds an
 * implicit reference because it obtained the GdlLayer* from
 * GdlLayerOf() (which returns NULLPTR once the layer is deleted).
 * There is still a narrow race: GdlLayerOf returns L, then another
 * thread deletes L, then FillRect writes to L->Buffer. In 2kOS the
 * only callers are kernel threads and Basecon, which own their
 * layers for the lifetime of the system. Do not add dynamic
 * create/destroy of app layers without extending the reference
 * model (e.g. per-layer refcount).
 * ========================================================================== */

STATIC GdlLayer *GdlResolveLayer(GdlLayer *Layer) {
    if (Layer) return Layer;
    return GdlLayerOf(0);
}

INT GdlFillRect(GdlLayer *Layer, INT32 X, INT32 Y,
                UINT32 W, UINT32 H, UINT32 Argb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L || !L->Enabled) RETURN(NO_OBJECT);
    if (!L->Buffer) RETURN(NO_OBJECT);
    if (!L->Device || !L->Device->Ops || !L->Device->Ops->FillRect) {
        RETURN(NOT_SUPPORTED);
    }

    if (X < 0) {
        if ((INT32)W <= -X) return SUCCESS;
        W -= (UINT32)(-X);
        X = 0;
    }
    if (Y < 0) {
        if ((INT32)H <= -Y) return SUCCESS;
        H -= (UINT32)(-Y);
        Y = 0;
    }
    if (X + (INT32)W > (INT32)L->Mode.Width)
        W = (UINT32)((INT32)L->Mode.Width - X);
    if (Y + (INT32)H > (INT32)L->Mode.Height)
        H = (UINT32)((INT32)L->Mode.Height - Y);
    if (W == 0 || H == 0) return SUCCESS;

    INT Rc = L->Device->Ops->FillRect(L, X, Y, W, H, Argb);
    if (Rc == SUCCESS) GdlMarkDirty(L, X, Y, W, H);
    return Rc;
}

INT GdlBlit(GdlLayer *Layer, INT32 X, INT32 Y,
            UINT32 W, UINT32 H, CONST UINT32 *Src) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L || !Src) RETURN(INCORRECT_VALUE);
    if (!L->Enabled) RETURN(NO_OBJECT);
    if (!L->Buffer) RETURN(NO_OBJECT);
    if (!L->Device || !L->Device->Ops || !L->Device->Ops->Blit) {
        RETURN(NOT_SUPPORTED);
    }
    if (W == 0 || H == 0) return SUCCESS;

    INT Rc = L->Device->Ops->Blit(L, X, Y, W, H, Src);
    if (Rc == SUCCESS) GdlMarkDirty(L, X, Y, W, H);
    return Rc;
}

INT GdlPutPixel(GdlLayer *Layer, INT32 X, INT32 Y, UINT32 Argb) {
    return GdlFillRect(Layer, X, Y, 1, 1, Argb);
}

INT GdlGetPixel(GdlLayer *Layer, INT32 X, INT32 Y, UINT32 *OutArgb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L || !OutArgb) RETURN(INCORRECT_VALUE);
    if (!L->Device || !L->Device->Ops || !L->Device->Ops->ReadPixel) {
        RETURN(NOT_SUPPORTED);
    }
    return L->Device->Ops->ReadPixel(L, X, Y, OutArgb);
}

INT GdlDrawRect(GdlLayer *Layer, INT32 X, INT32 Y,
                UINT32 W, UINT32 H, UINT32 Argb) {
    if (W < 2 || H < 2) return GdlFillRect(Layer, X, Y, W, H, Argb);
    GdlFillRect(Layer, X, Y, W, 1, Argb);
    GdlFillRect(Layer, X, Y + (INT32)H - 1, W, 1, Argb);
    GdlFillRect(Layer, X, Y, 1, H, Argb);
    GdlFillRect(Layer, X + (INT32)W - 1, Y, 1, H, Argb);
    return SUCCESS;
}

INT GdlClearLayer(GdlLayer *Layer, UINT32 Argb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L) RETURN(NO_OBJECT);
    return GdlFillRect(L, 0, 0, L->Mode.Width, L->Mode.Height, Argb);
}

/* ============================================================================
 * Text
 *
 * Stack-allocated glyph scratch, not a global. The previous
 * STATIC GGlyphBuf was a data race: two CPUs drawing text at the
 * same time would corrupt each other's glyph. 8*16*4 = 512 bytes on
 * the stack is fine; text drawing is not a hot path.
 * ========================================================================== */

#define GDL_GLYPH_W 8
#define GDL_GLYPH_H 16

STATIC INT GdlBlitGlyph(GdlLayer *L, CHAR C, INT32 X, INT32 Y,
                        UINT32 FgArgb, UINT32 BgArgb) {
    CONST UINT8 (*Glyph)[16] = FontGetGlyph(C);
    if (!Glyph) return SUCCESS;

    UINT32 GlyphBuf[GDL_GLYPH_W * GDL_GLYPH_H];
    for (UINT32 Row = 0; Row < GDL_GLYPH_H; Row++) {
        UINT8 Bits = (*Glyph)[Row];
        for (UINT32 Col = 0; Col < GDL_GLYPH_W; Col++) {
            GlyphBuf[Row * GDL_GLYPH_W + Col] =
                (Bits & (0x80 >> Col)) ? FgArgb : BgArgb;
        }
    }

    return GdlBlit(L, X, Y, GDL_GLYPH_W, GDL_GLYPH_H, GlyphBuf);
}

INT GdlDrawChar(GdlLayer *Layer, CHAR C, INT32 X, INT32 Y,
                UINT32 FgArgb, UINT32 BgArgb) {
    return GdlBlitGlyph(Layer, C, X, Y, FgArgb, BgArgb);
}

INT GdlDrawString(GdlLayer *Layer, CONST CHAR *Str,
                  INT32 X, INT32 Y, UINT32 FgArgb, UINT32 BgArgb) {
    if (!Str) RETURN(INCORRECT_VALUE);
    INT32 CurX = X, CurY = Y;
    while (*Str) {
        if (*Str == '\n') { CurX = X; CurY += FONT_LINE_HEIGHT; Str++; continue; }
        if (*Str == '\r') { CurX = X; Str++; continue; }
        GdlBlitGlyph(Layer, *Str, CurX, CurY, FgArgb, BgArgb);
        CurX += FONT_WIDTH;
        Str++;
    }
    return SUCCESS;
}

/* ============================================================================
 * Bitmaps
 * ========================================================================== */

INT GdlDrawBitmap(GdlLayer *Layer, CONST UINT32 *Src,
                  UINT32 BmpW, UINT32 BmpH, INT32 X, INT32 Y) {
    return GdlBlit(Layer, X, Y, BmpW, BmpH, Src);
}

INT GdlDrawBitmapScaled(GdlLayer *Layer, CONST UINT32 *Src,
                        UINT32 SrcW, UINT32 SrcH,
                        UINT32 DstW, UINT32 DstH,
                        INT32 X, INT32 Y) {
    if (!Src || SrcW == 0 || SrcH == 0 || DstW == 0 || DstH == 0)
        return INCORRECT_VALUE;

    if (DstW == SrcW && DstH == SrcH) {
        return GdlBlit(Layer, X, Y, DstW, DstH, Src);
    }

    UINT32 *Tmp = (UINT32 *)MemoryAllocate(DstW * DstH * sizeof(UINT32));
    if (!Tmp) return NO_MEMORY;

    for (UINT32 Dy = 0; Dy < DstH; Dy++) {
        UINT32 Sy = (Dy * SrcH) / DstH;
        for (UINT32 Dx = 0; Dx < DstW; Dx++) {
            UINT32 Sx = (Dx * SrcW) / DstW;
            Tmp[Dy * DstW + Dx] = Src[Sy * SrcW + Sx];
        }
    }

    INT Rc = GdlBlit(Layer, X, Y, DstW, DstH, Tmp);
    MemoryFree(Tmp);
    return Rc;
}

/* ============================================================================
 * Cursor
 * ========================================================================== */

INT GdlCursorSet(GdlLayer *Layer, INT32 X, INT32 Y,
                 UINT32 W, UINT32 H, CONST UINT32 *Argb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L) RETURN(NO_OBJECT);
    if (!L->Buffer) RETURN(NO_OBJECT);
    if (!L->Device || !L->Device->Ops) RETURN(NOT_SUPPORTED);

    if (L->CursorDrawn) {
        GdlFillRect(L, L->LastCursorX, L->LastCursorY,
                    (UINT32)L->CursorW, (UINT32)L->CursorH, 0x00000000);
        L->CursorDrawn = FALSE;
    }

    L->CursorX = X;
    L->CursorY = Y;
    L->CursorW = W;
    L->CursorH = H;

    if (L->Device->Ops->SetCursor) {
        return L->Device->Ops->SetCursor(L, X, Y, W, H, Argb,
                                         L->CursorVisible);
    }

    if (Argb && W > 0 && H > 0) {
        INT Rc = GdlDrawBitmap(L, Argb, W, H, X, Y);
        if (Rc == SUCCESS) {
            L->LastCursorX = X;
            L->LastCursorY = Y;
            L->CursorDrawn = TRUE;
        }
        return Rc;
    }
    return SUCCESS;
}

INT GdlCursorShow(GdlLayer *L) {
    if (!L) RETURN(NO_OBJECT);
    L->CursorVisible = TRUE;
    if (L->Device && L->Device->Ops && L->Device->Ops->SetCursor) {
        return L->Device->Ops->SetCursor(L, L->CursorX, L->CursorY,
                                         L->CursorW, L->CursorH,
                                         NULLPTR, TRUE);
    }
    return SUCCESS;
}

INT GdlCursorHide(GdlLayer *L) {
    if (!L) RETURN(NO_OBJECT);

    if (L->CursorDrawn && L->Buffer) {
        GdlFillRect(L, L->LastCursorX, L->LastCursorY,
                    (UINT32)L->CursorW, (UINT32)L->CursorH, 0x00000000);
        L->CursorDrawn = FALSE;
    }

    L->CursorVisible = FALSE;
    if (L->Device && L->Device->Ops && L->Device->Ops->SetCursor) {
        return L->Device->Ops->SetCursor(L, L->CursorX, L->CursorY,
                                         L->CursorW, L->CursorH,
                                         NULLPTR, FALSE);
    }
    return SUCCESS;
}

/* ============================================================================
 * Software framebuffer backend
 *
 * SoftFB's draw ops write ARGB into L->Buffer directly. The
 * "present" op copies the device's OutBuffer into the physical
 * scanout at FB->VirtAddr, line by line, honouring BytesPerPixel
 * and the pixel format. It does NOT go through FB->BackBuffer:
 * GDL owns the composite output, and Framebuffer's raw API is
 * reserved for Fatal/early boot.
 * ========================================================================== */

STATIC INLINE UINT32 SoftFbStride(CONST GdlMode *M) {
    UINT32 S = M->Pitch / 4;
    if (S == 0) S = M->Width;
    return S;
}

STATIC INT SoftFbFillRect(GdlLayer *L, INT32 X, INT32 Y,
                          UINT32 W, UINT32 H, UINT32 Argb) {
    if (!L || !L->Buffer) return DEVICE_INVALID;

    if (X < 0) { if ((INT32)W <= -X) return SUCCESS; W -= (UINT32)(-X); X = 0; }
    if (Y < 0) { if ((INT32)H <= -Y) return SUCCESS; H -= (UINT32)(-Y); Y = 0; }
    if ((UINT32)X >= L->Mode.Width)  return SUCCESS;
    if ((UINT32)Y >= L->Mode.Height) return SUCCESS;
    if ((UINT32)X + W > L->Mode.Width)  W = L->Mode.Width  - (UINT32)X;
    if ((UINT32)Y + H > L->Mode.Height) H = L->Mode.Height - (UINT32)Y;
    if (W == 0 || H == 0) return SUCCESS;

    UINT32 Stride = SoftFbStride(&L->Mode);
    for (UINT32 Row = 0; Row < H; Row++) {
        UINT32 *Dst = L->Buffer + (UINT32)(Y + (INT32)Row) * Stride
                                 + (UINT32)X;
        for (UINT32 Col = 0; Col < W; Col++) Dst[Col] = Argb;
    }
    return SUCCESS;
}

STATIC INT SoftFbBlit(GdlLayer *L, INT32 X, INT32 Y,
                      UINT32 W, UINT32 H, CONST UINT32 *Src) {
    if (!L || !L->Buffer || !Src) return INCORRECT_VALUE;

    UINT32 SrcStride = W;   /* stride of the source bitmap, unchanged */
    UINT32 DstX = (X < 0) ? 0 : (UINT32)X;
    UINT32 DstY = (Y < 0) ? 0 : (UINT32)Y;

    UINT32 SrcX = (X < 0) ? (UINT32)(-X) : 0;
    UINT32 SrcY = (Y < 0) ? (UINT32)(-Y) : 0;

    if (SrcX >= W || SrcY >= H) return SUCCESS;
    if (DstX >= L->Mode.Width || DstY >= L->Mode.Height) return SUCCESS;

    UINT32 CopyW = W - SrcX;
    UINT32 CopyH = H - SrcY;
    if (DstX + CopyW > L->Mode.Width)  CopyW = L->Mode.Width  - DstX;
    if (DstY + CopyH > L->Mode.Height) CopyH = L->Mode.Height - DstY;
    if (CopyW == 0 || CopyH == 0) return SUCCESS;

    UINT32 LStride = SoftFbStride(&L->Mode);

    for (UINT32 Row = 0; Row < CopyH; Row++) {
        UINT32 *Dst = L->Buffer + (DstY + Row) * LStride + DstX;
        CONST UINT32 *S = Src + (USIZE)(SrcY + Row) * SrcStride + SrcX;

        for (UINT32 Col = 0; Col < CopyW; Col++) {
            UINT32 Px = S[Col];
            UINT32 A  = (Px >> 24) & 0xFF;
            if (A == 0)   continue;
            if (A == 255) { Dst[Col] = Px; continue; }

            UINT32 D = Dst[Col];
            UINT32 Inv = 255 - A;
            UINT32 R = (((Px >> 16) & 0xFF) * A + ((D >> 16) & 0xFF) * Inv + 127) / 255;
            UINT32 G = (((Px >>  8) & 0xFF) * A + ((D >>  8) & 0xFF) * Inv + 127) / 255;
            UINT32 B = (( Px        & 0xFF) * A + ( D        & 0xFF) * Inv + 127) / 255;
            Dst[Col] = (0xFFu << 24) | (R << 16) | (G << 8) | B;
        }
    }
    return SUCCESS;
}

STATIC INT SoftFbReadPixel(GdlLayer *L, INT32 X, INT32 Y, UINT32 *OutArgb) {
    if (!L || !L->Buffer || !OutArgb) return DEVICE_INVALID;
    if (X < 0 || Y < 0 ||
        (UINT32)X >= L->Mode.Width || (UINT32)Y >= L->Mode.Height) {
        return INCORRECT_VALUE;
    }
    UINT32 Stride = SoftFbStride(&L->Mode);
    *OutArgb = L->Buffer[(UINT32)Y * Stride + (UINT32)X];
    return SUCCESS;
}

/*
 * Push the composite image (Dev->OutBuffer) to the physical
 * scanout. Honours FramebufferFormat and BytesPerPixel. Only the
 * last-present rectangle is copied: for a full-redraw that is the
 * whole screen, for an incremental one it is just the dirty bbox.
 */
STATIC INT SoftFbPresent(GdlLayer *Root, BOOL FullRedraw) {
    (VOID)FullRedraw;
    if (!Root) return DEVICE_INVALID;

    GdlDevice *Dev = Root->Device;
    if (!Dev || !Dev->OutBuffer) return DEVICE_INVALID;

    Framebuffer *FB = FramebufferGet();
    if (!FB || !FB->Initialized || !FB->VirtAddr) return DEVICE_INVALID;

    INT32 X0 = Dev->LastPresentX0;
    INT32 Y0 = Dev->LastPresentY0;
    INT32 X1 = Dev->LastPresentX1;
    INT32 Y1 = Dev->LastPresentY1;
    if (Dev->LastPresentFull) {
        X0 = 0; Y0 = 0;
        X1 = (INT32)Dev->Mode.Width;
        Y1 = (INT32)Dev->Mode.Height;
    }
    if (X0 < 0) X0 = 0;
    if (Y0 < 0) Y0 = 0;
    if (X1 > (INT32)Dev->Mode.Width)  X1 = (INT32)Dev->Mode.Width;
    if (Y1 > (INT32)Dev->Mode.Height) Y1 = (INT32)Dev->Mode.Height;
    if (X0 >= X1 || Y0 >= Y1) return SUCCESS;

    if ((UINT32)X1 > FB->Width)   X1 = (INT32)FB->Width;
    if ((UINT32)Y1 > FB->Height)  Y1 = (INT32)FB->Height;

    UINT32 SrcStride = Dev->Mode.Pitch / 4;
    if (SrcStride == 0) SrcStride = Dev->Mode.Width;

    UINT8 *DstBase = (UINT8 *)FB->VirtAddr;
    UINT32 DstPitch = FB->Pitch;
    UINT8  Bpp      = FB->BytesPerPixel;

    for (INT32 Row = Y0; Row < Y1; Row++) {
        CONST UINT32 *Src = Dev->OutBuffer + (UINT32)Row * SrcStride + (UINT32)X0;
        UINT8 *Dst = DstBase + (USIZE)Row * DstPitch;

        switch (Bpp) {
        case 4: {
            UINT32 *D = (UINT32 *)(Dst + (UINT32)X0 * 4);
            if (FB->Format == FB_FORMAT_RGB888) {
                for (INT32 Col = X0; Col < X1; Col++) {
                    UINT32 Px = *Src++;
                    D[Col - X0] = (Px & 0x00FFFFFFu);
                }
            } else if (FB->Format == FB_FORMAT_BGR888) {
                for (INT32 Col = X0; Col < X1; Col++) {
                    UINT32 Px = *Src++;
                    UINT32 R = (Px >> 16) & 0xFF;
                    UINT32 G = (Px >>  8) & 0xFF;
                    UINT32 B =  Px        & 0xFF;
                    D[Col - X0] = (B << 16) | (G << 8) | R;
                }
            } else {
                for (INT32 Col = X0; Col < X1; Col++) D[Col - X0] = *Src++;
            }
            break;
        }
        case 3: {
            UINT8 *D = Dst + (UINT32)X0 * 3;
            for (INT32 Col = X0; Col < X1; Col++) {
                UINT32 Px = *Src++;
                D[0] = (UINT8)((Px >> 16) & 0xFF);
                D[1] = (UINT8)((Px >>  8) & 0xFF);
                D[2] = (UINT8)( Px        & 0xFF);
                D += 3;
            }
            break;
        }
        case 2: {
            UINT16 *D = (UINT16 *)(Dst + (UINT32)X0 * 2);
            for (INT32 Col = X0; Col < X1; Col++) {
                UINT32 Px = *Src++;
                UINT32 R = (Px >> 16) & 0xFF;
                UINT32 G = (Px >>  8) & 0xFF;
                UINT32 B =  Px        & 0xFF;
                D[Col - X0] = (UINT16)(((R >> 3) << 11) |
                                        ((G >> 2) << 5) |
                                         (B >> 3));
            }
            break;
        }
        default:
            return NOT_SUPPORTED;
        }
    }

    return SUCCESS;
}

STATIC GdlOps GSoftFbOps = {
    .FillRect  = SoftFbFillRect,
    .Blit      = SoftFbBlit,
    .SetCursor = NULLPTR,
    .Present   = SoftFbPresent,
    .SetMode   = NULLPTR,
    .ReadPixel = SoftFbReadPixel,
};

INT GdlAttachSoftwareFramebuffer(VOID) {
    Framebuffer *FB = FramebufferGet();
    if (!FB || !FB->Initialized) RETURN(NO_OBJECT);

    GdlMode M;
    MemSet(&M, 0, sizeof(M));
    M.Width         = FB->Width;
    M.Height        = FB->Height;
    M.Pitch         = FB->Pitch;
    M.BytesPerPixel = FB->BytesPerPixel;
    M.PhysAddr      = FB->PhysAddr;
    M.VirtAddr      = FB->VirtAddr;

    switch (FB->Format) {
    case FB_FORMAT_RGB888: M.Format = GDL_FMT_XRGB8888; break;
    case FB_FORMAT_BGR888: M.Format = GDL_FMT_XRGB8888; break;
    case FB_FORMAT_RGB565: M.Format = GDL_FMT_RGB565;   break;
    default:               M.Format = GDL_FMT_UNKNOWN;  break;
    }

    INT Rc = GdlRegisterDevice("softfb", &M,
                               GDL_FLAG_SOFTWARE | GDL_FLAG_DOUBLE_BUFFER,
                               &GSoftFbOps, FB);
    if (Rc != SUCCESS) RETURN(Rc);

    GdlSetDevicePriority("softfb", GDL_PRIO_SOFTFB);

    GdlLayer *Root = GdlLayerOf(0);
    if (!Root) {
        GdlUnregisterDevice(GdlGetPrimaryDevice());
        RETURN(DEVICE_ERROR);
    }

    UINT32 Bg = 0xFF000000;
    UINT32 Fg = 0xFFE0E0E0;
    GdlFillRect(Root, 0, 0, M.Width, M.Height, Bg);
    GdlDrawString(Root, "FRAMEBUFFER: OK", 8, 8, Fg, Bg);
    GdlMarkFullDirty(Root);
    GdlPresent(TRUE);

    StdOutPrintf("gdl: attached software framebuffer as 'softfb' (%ux%u bpp=%u)\n",
                 M.Width, M.Height, M.BytesPerPixel);
    RETURN(SUCCESS);
}

/* ============================================================================
 * Query
 * ========================================================================== */

UINT32 GdlGetWidth(VOID) {
    GdlDevice *D = GPrimaryDevice;
    return D ? D->Mode.Width : 0;
}

UINT32 GdlGetHeight(VOID) {
    GdlDevice *D = GPrimaryDevice;
    return D ? D->Mode.Height : 0;
}

UINT32 GdlGetPitch(VOID) {
    GdlDevice *D = GPrimaryDevice;
    return D ? D->Mode.Pitch : 0;
}

/* ============================================================================
 * Diagnostics
 * ========================================================================== */

VOID GdlDump(VOID) {
    if (!GGdlInitialized) {
        StdOutPrintf("gdl: not initialized\n");
        return;
    }

    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);
    StdOutPrintf("gdl: %u device(s)\n", GGdlDeviceCount);
    ListHead *Pos;
    ListForEach(Pos, &GGdlDevices) {
        GdlDevice *D = ListEntry(Pos, GdlDevice, Node);
        StdOutPrintf("  [%u] %s %ux%u fmt=%d bpp=%u flags=0x%X layers=%u%s\n",
                      D->Index, D->Name,
                      D->Mode.Width, D->Mode.Height,
                      (INT)D->Mode.Format, D->Mode.BytesPerPixel,
                      D->Flags, D->LayerCount,
                      D == GPrimaryDevice ? " (primary)" : "");

        for (UINT32 Li = 0; Li < D->LayerCount; Li++) {
            GdlLayer *L = &D->Layers[Li];
            if (!L->Device) continue;
            StdOutPrintf("      layer %u '%s' enabled=%u cursor=%u buf=%p dirty=%u%s\n",
                          L->Index, L->Name,
                          L->Enabled ? 1 : 0,
                          L->IsCursorLayer ? 1 : 0,
                          (VOID *)L->Buffer,
                          L->DirtyCount,
                          L->DirtyFull ? " (full)" : "");
        }
    }
    SpinLockReleaseIrq(&GGdlLock, F);
}

/* ============================================================================
* Line drawing — Bresenham's algorithm
* ========================================================================== */
INT GdlDrawLine(GdlLayer *Layer, INT32 X0, INT32 Y0, INT32 X1, INT32 Y1, UINT32 Argb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L || !L->Enabled) RETURN(NO_OBJECT);

    INT32 Dx = (X1 > X0) ? (X1 - X0) : (X0 - X1);
    INT32 Dy = (Y1 > Y0) ? (Y1 - Y0) : (Y0 - Y1);
    INT32 Sx = (X0 < X1) ? 1 : -1;
    INT32 Sy = (Y0 < Y1) ? 1 : -1;
    INT32 Err = Dx - Dy;

    /* Safety cap to avoid infinite loops on pathological inputs */
    INT32 MaxSteps = Dx + Dy + 16;
    if (MaxSteps > 16384) MaxSteps = 16384;

    INT32 MinX = X0, MaxX = X0, MinY = Y0, MaxY = Y0;

    for (INT32 I = 0; I < MaxSteps; I++) {
        GdlPutPixel(L, X0, Y0, Argb);
        if (X0 == X1 && Y0 == Y1) break;
        INT32 E2 = 2 * Err;
        if (E2 > -Dy) { Err -= Dy; X0 += Sx; }
        if (E2 <  Dx) { Err += Dx; Y0 += Sy; }
        if (X0 < MinX) MinX = X0; if (X0 > MaxX) MaxX = X0;
        if (Y0 < MinY) MinY = Y0; if (Y0 > MaxY) MaxY = Y0;
    }

    GdlMarkDirty(L, MinX, MinY,
                 (UINT32)(MaxX - MinX + 1),
                 (UINT32)(MaxY - MinY + 1));
    RETURN(SUCCESS);
}

/* ============================================================================
* Circle outline — midpoint circle algorithm
* ========================================================================== */
INT GdlDrawCircle(GdlLayer *Layer, INT32 Cx, INT32 Cy, UINT32 Radius, UINT32 Argb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L || !L->Enabled) RETURN(NO_OBJECT);
    if (Radius == 0) return GdlPutPixel(L, Cx, Cy, Argb);
    if (Radius > 8192) Radius = 8192;

    INT32 X = 0;
    INT32 Y = (INT32)Radius;
    INT32 D = 3 - 2 * Y;

    while (Y >= X) {
        GdlPutPixel(L, Cx + X, Cy + Y, Argb);
        GdlPutPixel(L, Cx - X, Cy + Y, Argb);
        GdlPutPixel(L, Cx + X, Cy - Y, Argb);
        GdlPutPixel(L, Cx - X, Cy - Y, Argb);
        GdlPutPixel(L, Cx + Y, Cy + X, Argb);
        GdlPutPixel(L, Cx - Y, Cy + X, Argb);
        GdlPutPixel(L, Cx + Y, Cy - X, Argb);
        GdlPutPixel(L, Cx - Y, Cy - X, Argb);

        if (D > 0) {
            Y--;
            D += 4 * (X - Y) + 10;
        } else {
            D += 4 * X + 6;
        }
        X++;
    }

    INT32 R = (INT32)Radius;
    GdlMarkDirty(L, Cx - R, Cy - R, (UINT32)(2 * R + 1), (UINT32)(2 * R + 1));
    RETURN(SUCCESS);
}

/* ============================================================================
* Filled circle — scanline fill with integer sqrt
* ========================================================================== */
STATIC INT32 GdlISqrt(INT32 N) {
    if (N <= 0) return 0;
    INT32 X = N;
    INT32 Y = (X + 1) / 2;
    while (Y < X) { X = Y; Y = (X + N / X) / 2; }
    return X;
}

INT GdlFillCircle(GdlLayer *Layer, INT32 Cx, INT32 Cy, UINT32 Radius, UINT32 Argb) {
    GdlLayer *L = GdlResolveLayer(Layer);
    if (!L || !L->Enabled) RETURN(NO_OBJECT);
    if (Radius == 0) return GdlPutPixel(L, Cx, Cy, Argb);
    if (Radius > 8192) Radius = 8192;

    INT32 R = (INT32)Radius;
    INT32 R2 = R * R;
    for (INT32 Y = -R; Y <= R; Y++) {
        INT32 Dy = R2 - Y * Y;
        if (Dy < 0) continue;
        INT32 HalfW = GdlISqrt(Dy);
        GdlFillRect(L, Cx - HalfW, Cy + Y, (UINT32)(2 * HalfW + 1), 1, Argb);
    }

    GdlMarkDirty(L, Cx - R, Cy - R, (UINT32)(2 * R + 1), (UINT32)(2 * R + 1));
    RETURN(SUCCESS);
}