#pragma once

#include <Drivers/Framebuffer.h>
#include <SpinLock.h>
#include <Return.h>
#include <Mutex.h>
#include <Types.h>
#include <List.h>

#define GDL_MAX_LAYERS          128
#define GDL_MAX_DEVICES         4
#define GDL_NAME_MAX            32
#define GDL_MAX_DIRTY_RECTS     16
#define GDL_CURSOR_LAYER_INDEX  (GDL_MAX_LAYERS - 1)

#define GDL_PRIO_NONE       0
#define GDL_PRIO_SOFTFB     10
#define GDL_PRIO_VMSVGA     90
#define GDL_PRIO_VIRTIO     80
#define GDL_PRIO_I915       95
#define GDL_PRIO_DEFAULT    50

typedef enum {
    GDL_FMT_ARGB8888 = 0,
    GDL_FMT_XRGB8888 = 1,
    GDL_FMT_RGB565   = 2,
    GDL_FMT_RGB888   = 3,
    GDL_FMT_UNKNOWN  = 0xFF,
} GdlFormat;

#define GDL_FLAG_SOFTWARE       (1u << 0)
#define GDL_FLAG_HW_2D          (1u << 1)
#define GDL_FLAG_HW_CURSOR      (1u << 2)
#define GDL_FLAG_VSYNC          (1u << 3)
#define GDL_FLAG_DOUBLE_BUFFER  (1u << 4)

/* Win95-style widget drawing */
#define GDL_BTN_NORMAL   0
#define GDL_BTN_PRESSED  1
#define GDL_BTN_DISABLED 2
#define GDL_BTN_FOCUS    3

typedef struct {
    UINT32       Width;
    UINT32       Height;
    UINT32       Pitch;
    GdlFormat    Format;
    UINT8        BytesPerPixel;
    UINT64       PhysAddr;
    VOID        *VirtAddr;
} GdlMode;

typedef struct GdlDevice GdlDevice;
typedef struct GdlLayer  GdlLayer;

typedef struct GdlOps {
    INT (*FillRect)(GdlLayer *Layer, INT32 X, INT32 Y,
                    UINT32 W, UINT32 H, UINT32 Argb);
    INT (*Blit)    (GdlLayer *Layer, INT32 X, INT32 Y,
                    UINT32 W, UINT32 H, CONST UINT32 *Src);
    INT (*SetCursor)(GdlLayer *Layer, INT32 X, INT32 Y,
                     UINT32 W, UINT32 H, CONST UINT32 *Argb, BOOL Visible);
    INT (*Present)  (GdlLayer *Layer, BOOL FullRedraw);
    INT (*SetMode)  (GdlLayer *Layer, CONST GdlMode *Mode);
    INT (*ReadPixel)(GdlLayer *Layer, INT32 X, INT32 Y, UINT32 *OutArgb);
} GdlOps;

struct GdlLayer {
    ListHead         Node;
    CHAR             Name[GDL_NAME_MAX];
    UINT32           Index;
    GdlDevice       *Device;

    GdlMode          Mode;

    UINT32          *Buffer;
    BOOL             OwnBuffer;

    BOOL             Enabled;
    BOOL             IsCursorLayer;

    BOOL             Opaque;
    INT32            ZIndex;
    INT32            PosX, PosY;

    INT32            CursorX, CursorY;
    UINT32           CursorW, CursorH;
    BOOL             CursorVisible;
    BOOL             CursorDrawn;
    INT32            LastCursorX, LastCursorY;

    /*
     * Dirty tracking. Protected by DirtyLock. Short critical
     * sections only; never held across a draw call.
     */
    SpinLock         DirtyLock;
    struct {
        INT32  X0, Y0, X1, Y1;
    } Dirty[GDL_MAX_DIRTY_RECTS];
    UINT32           DirtyCount;
    VOLATILE BOOL    DirtyFull;
};

struct GdlDevice {
    ListHead    Node;
    CHAR        Name[GDL_NAME_MAX];
    UINT32      Index;
    UINT32      Flags;

    GdlMode     Mode;

    GdlOps     *Ops;
    VOID       *Private;

    GdlLayer    Layers[GDL_MAX_LAYERS];
    UINT32      LayerCount;

    /*
     * Serialises the whole compose+present pipeline. Held across
     * GdlPresent, but NOT across draw calls (GdlFillRect etc.).
     * Must be a mutex, not a spinlock: Present does memory
     * bandwidth-heavy work and, for some drivers, I/O.
     */
    Mutex       PresentLock;

    /*
     * Composite output buffer (ARGB), full screen. Written only
     * under PresentLock. Never touched by draw calls.
     */
    UINT32     *OutBuffer;

    /* Bounding box of everything that has changed since the last
     * present. Protected by a short spinlock; read and reset under
     * PresentLock. */
    SpinLock    DirtyLock;
    INT32       PendX0, PendY0, PendX1, PendY1;
    BOOL        PendFull;
    BOOL        AnyDirty;

    INT32       LastPresentX0, LastPresentY0, LastPresentX1, LastPresentY1;
    BOOL        LastPresentFull;

    UINT32      Priority;
};

INT GdlRegisterDevice(CONST CHAR *Name, CONST GdlMode *Mode,
                      UINT32 Flags, GdlOps *Ops, VOID *Private);
GdlDevice *GdlFindDevice(CONST CHAR *Name);
GdlDevice *GdlGetPrimaryDevice(VOID);
INT GdlUnregisterDevice(GdlDevice *Dev);
VOID GdlInit(VOID);
INT GdlInitGpus(VOID);
INT GdlSwitchGpu(CONST CHAR *Name);

typedef struct {
    CHAR   Name[GDL_NAME_MAX];
    UINT32 Priority;
    BOOL   IsPrimary;
} GdlGpuInfo;
UINT32 GdlGpuEnumerate(GdlGpuInfo *Out, UINT32 Max);
VOID GdlSetDevicePriority(CONST CHAR *Name, UINT32 Priority);

INT  GdlCreateLayer(GdlDevice *Dev, UINT32 Index, CONST CHAR *Name);
INT  GdlDeleteLayer(GdlDevice *Dev, UINT32 Index);
INT  GdlEnableLayer(GdlLayer *Layer);
INT  GdlDisableLayer(GdlLayer *Layer);
GdlLayer *GdlLayerOf(UINT32 Index);
INT GdlSetLayerPosition(GdlLayer *L, INT32 X, INT32 Y);

INT GdlFillRect(GdlLayer *Layer, INT32 X, INT32 Y,
                UINT32 W, UINT32 H, UINT32 Argb);
INT GdlBlit    (GdlLayer *Layer, INT32 X, INT32 Y,
                UINT32 W, UINT32 H, CONST UINT32 *Src);
INT GdlPutPixel(GdlLayer *Layer, INT32 X, INT32 Y, UINT32 Argb);
INT GdlGetPixel(GdlLayer *Layer, INT32 X, INT32 Y, UINT32 *OutArgb);
INT GdlDrawRect(GdlLayer *Layer, INT32 X, INT32 Y,
                UINT32 W, UINT32 H, UINT32 Argb);
INT GdlClearLayer(GdlLayer *Layer, UINT32 Argb);
INT GdlDrawString(GdlLayer *Layer, CONST CHAR *Str,
                  INT32 X, INT32 Y, UINT32 FgArgb, UINT32 BgArgb);
INT GdlDrawChar  (GdlLayer *Layer, CHAR C, INT32 X, INT32 Y,
                  UINT32 FgArgb, UINT32 BgArgb);
INT GdlDrawBitmap(GdlLayer *Layer, CONST UINT32 *Src,
                  UINT32 BmpW, UINT32 BmpH, INT32 X, INT32 Y);
INT GdlDrawBitmapScaled(GdlLayer *Layer, CONST UINT32 *Src,
                        UINT32 SrcW, UINT32 SrcH,
                        UINT32 DstW, UINT32 DstH, INT32 X, INT32 Y);

INT GdlCursorSet   (GdlLayer *Layer, INT32 X, INT32 Y,
                    UINT32 W, UINT32 H, CONST UINT32 *Argb);
INT GdlCursorShow  (GdlLayer *Layer);
INT GdlCursorHide  (GdlLayer *Layer);

INT GdlPresent(BOOL FullRedraw);

VOID GdlMarkDirty(GdlLayer *Layer, INT32 X, INT32 Y, UINT32 W, UINT32 H);
VOID GdlMarkFullDirty(GdlLayer *Layer);

INT GdlDrawLine(GdlLayer *Layer, INT32 X0, INT32 Y0, INT32 X1, INT32 Y1, UINT32 Argb);
INT GdlDrawCircle(GdlLayer *Layer, INT32 Cx, INT32 Cy, UINT32 Radius, UINT32 Argb);
INT GdlFillCircle(GdlLayer *Layer, INT32 Cx, INT32 Cy, UINT32 Radius, UINT32 Argb);

UINT32 GdlGetWidth(VOID);
UINT32 GdlGetHeight(VOID);
UINT32 GdlGetPitch(VOID);

INT  GdlAttachSoftwareFramebuffer(VOID);
GdlLayer *GdlGetPrimaryRootLayer(VOID);

STATIC INLINE UINT32 GdlColorFromFb(FramebufferColor C) {
    return ((UINT32)C.A << 24) | ((UINT32)C.R << 16) | ((UINT32)C.G << 8) | C.B;
}
STATIC INLINE UINT32 GdlColorFromArgb(UINT32 A) { return A; }

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define GDL_COLOR(X) _Generic((X),          \
    FramebufferColor: GdlColorFromFb,       \
    default:          GdlColorFromArgb)(X)
#else
#define GDL_COLOR(X) GdlColorFromFb(X)
#endif

BOOL GdlIsInitialized(VOID);
VOID GdlDump(VOID);

INT  GdlAllocLayerSlot(GdlDevice *Dev);
INT  GdlSetLayerZIndex(GdlLayer *L, INT32 Z);
INT  GdlResizeLayer(GdlLayer *L, UINT32 W, UINT32 H);
