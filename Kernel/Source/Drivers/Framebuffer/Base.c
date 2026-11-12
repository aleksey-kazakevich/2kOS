#include <Drivers/Framebuffer.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Mem/Paging.h>
#include <Asm/Cpu.h>
#include <KDriver.h>
#include <Return.h>

Framebuffer GFramebuffer = {0};

/* ============================================================================
 * Color conversion (ARGB → native)
 * ============================================================================ */

UINT32 ColorToPixel(FramebufferColor C) {
    switch (GFramebuffer.Format) {
    case FB_FORMAT_RGB888:
        return ((UINT32)C.R << 16) | ((UINT32)C.G << 8) | C.B;
    case FB_FORMAT_BGR888:
        return ((UINT32)C.B << 16) | ((UINT32)C.G << 8) | C.R;
    case FB_FORMAT_RGB565:
        return ((UINT32)(C.R >> 3) << 11) |
               ((UINT32)(C.G >> 2) << 5)  |
                (UINT32)(C.B >> 3);
    default:
        return 0;
    }
}

STATIC INLINE UINT32 ArgbToNative(UINT32 Argb) {
    FramebufferColor C = {
        (UINT8)((Argb >> 16) & 0xFF),
        (UINT8)((Argb >>  8) & 0xFF),
        (UINT8)( Argb        & 0xFF),
        255
    };
    return ColorToPixel(C);
}

/* ============================================================================
 * Clipping
 * ============================================================================ */

STATIC INLINE BOOL ClipRect(INT32 *X, INT32 *Y, UINT32 *W, UINT32 *H) {
    INT32 X0 = *X, Y0 = *Y;
    INT32 W32 = (INT32)*W, H32 = (INT32)*H;

    if (X0 < 0) { W32 += X0; X0 = 0; }
    if (Y0 < 0) { H32 += Y0; Y0 = 0; }
    if (X0 + W32 > (INT32)GFramebuffer.Width)
        W32 = (INT32)GFramebuffer.Width - X0;
    if (Y0 + H32 > (INT32)GFramebuffer.Height)
        H32 = (INT32)GFramebuffer.Height - Y0;

    if (W32 <= 0 || H32 <= 0) {
        *W = 0; *H = 0;
        return FALSE;
    }
    *X = X0; *Y = Y0;
    *W = (UINT32)W32; *H = (UINT32)H32;
    return TRUE;
}

/* ============================================================================
 * Raw fill / blit on the back buffer (caller must hold the lock)
 * ============================================================================ */

STATIC VOID BackBufferFillRect(INT32 X, INT32 Y, UINT32 W, UINT32 H,
                               UINT32 Pixel) {
    UINT8  Bpp   = GFramebuffer.BytesPerPixel;
    UINT8 *Base  = (UINT8 *)GFramebuffer.BackBuffer;
    UINT32 Pitch = GFramebuffer.Pitch;

    if (Bpp == 4) {
        UINT32 *Row = (UINT32 *)(Base + (USIZE)Y * Pitch + (USIZE)X * 4);
        for (UINT32 I = 0; I < H; I++) {
            UINT32 *P = Row;
            for (UINT32 J = 0; J < W; J++) P[J] = Pixel;
            Row = (UINT32 *)((UINT8 *)Row + Pitch);
        }
        return;
    }

    if (Bpp == 3) {
        UINT8 R = (UINT8)((Pixel >> 16) & 0xFF);
        UINT8 G = (UINT8)((Pixel >>  8) & 0xFF);
        UINT8 B = (UINT8)( Pixel        & 0xFF);
        UINT8 *Row = Base + (USIZE)Y * Pitch + (USIZE)X * 3;
        for (UINT32 I = 0; I < H; I++) {
            UINT8 *P = Row;
            for (UINT32 J = 0; J < W; J++) {
                P[0] = R; P[1] = G; P[2] = B;
                P += 3;
            }
            Row += Pitch;
        }
        return;
    }

    if (Bpp == 2) {
        UINT16 Pixel16 = (UINT16)Pixel;
        UINT16 *Row = (UINT16 *)(Base + (USIZE)Y * Pitch + (USIZE)X * 2);
        for (UINT32 I = 0; I < H; I++) {
            UINT16 *P = Row;
            for (UINT32 J = 0; J < W; J++) P[J] = Pixel16;
            Row = (UINT16 *)((UINT8 *)Row + Pitch);
        }
    }
}

STATIC VOID BackBufferBlitArgb(INT32 X, INT32 Y, UINT32 W, UINT32 H,
                               const UINT32 *Src) {
    UINT8  Bpp   = GFramebuffer.BytesPerPixel;
    UINT8 *Base  = (UINT8 *)GFramebuffer.BackBuffer;
    UINT32 Pitch = GFramebuffer.Pitch;

    if (Bpp == 4) {
        for (UINT32 I = 0; I < H; I++) {
            UINT32 *Dst = (UINT32 *)(Base + (USIZE)(Y + (INT32)I) * Pitch
                                          + (USIZE)X * 4);
            const UINT32 *S = Src + (USIZE)I * W;
            for (UINT32 J = 0; J < W; J++) {
                UINT32 Px = S[J];
                if (Px & 0xFF000000u) {
                    Dst[J] = ArgbToNative(Px);
                }
            }
        }
        return;
    }

    if (Bpp == 3) {
        for (UINT32 I = 0; I < H; I++) {
            UINT8 *Dst = Base + (USIZE)(Y + (INT32)I) * Pitch
                              + (USIZE)X * 3;
            const UINT32 *S = Src + (USIZE)I * W;
            for (UINT32 J = 0; J < W; J++) {
                UINT32 Px = S[J];
                if (!(Px & 0xFF000000u)) {
                    Dst += 3;
                    continue;
                }
                Dst[0] = (UINT8)((Px >> 16) & 0xFF);
                Dst[1] = (UINT8)((Px >>  8) & 0xFF);
                Dst[2] = (UINT8)( Px        & 0xFF);
                Dst += 3;
            }
        }
        return;
    }

    if (Bpp == 2) {
        for (UINT32 I = 0; I < H; I++) {
            UINT16 *Dst = (UINT16 *)(Base + (USIZE)(Y + (INT32)I) * Pitch
                                           + (USIZE)X * 2);
            const UINT32 *S = Src + (USIZE)I * W;
            for (UINT32 J = 0; J < W; J++) {
                UINT32 Px = S[J];
                if (Px & 0xFF000000u) {
                    Dst[J] = (UINT16)ArgbToNative(Px);
                }
            }
        }
    }
}

/* ============================================================================
 * Public raw access
 * ============================================================================ */

INT FramebufferFillRectRaw(INT32 X, INT32 Y, UINT32 W, UINT32 H, UINT32 Argb) {
    if (!GFramebuffer.Initialized || !GFramebuffer.BackBuffer)
        return DEVICE_INVALID;
    if (!ClipRect(&X, &Y, &W, &H)) return SUCCESS;

    UINTPTR F = SpinLockAcquireIrq(&GFramebuffer.Lock);
    BackBufferFillRect(X, Y, W, H, ArgbToNative(Argb));
    SpinLockReleaseIrq(&GFramebuffer.Lock, F);
    return SUCCESS;
}

INT FramebufferBlitRaw(INT32 X, INT32 Y, UINT32 W, UINT32 H, const UINT32 *Src) {
    if (!GFramebuffer.Initialized || !GFramebuffer.BackBuffer || !Src)
        return DEVICE_INVALID;
    if (!ClipRect(&X, &Y, &W, &H)) return SUCCESS;

    UINTPTR F = SpinLockAcquireIrq(&GFramebuffer.Lock);
    BackBufferBlitArgb(X, Y, W, H, Src);
    SpinLockReleaseIrq(&GFramebuffer.Lock, F);
    return SUCCESS;
}

INT FramebufferPutPixelRaw(INT32 X, INT32 Y, UINT32 Argb) {
    if (!GFramebuffer.Initialized || !GFramebuffer.BackBuffer)
        return DEVICE_INVALID;
    if (X < 0 || Y < 0 ||
        X >= (INT32)GFramebuffer.Width || Y >= (INT32)GFramebuffer.Height)
        return SUCCESS;

    UINT32 Pixel = ArgbToNative(Argb);
    UINTPTR F = SpinLockAcquireIrq(&GFramebuffer.Lock);

    UINT8 Bpp = GFramebuffer.BytesPerPixel;
    UINT8 *Dst = (UINT8 *)GFramebuffer.BackBuffer
               + (USIZE)Y * GFramebuffer.Pitch
               + (USIZE)X * Bpp;

    if (Bpp == 4)      *(UINT32 *)Dst = Pixel;
    else if (Bpp == 3) {
        Dst[0] = (UINT8)((Pixel >> 16) & 0xFF);
        Dst[1] = (UINT8)((Pixel >>  8) & 0xFF);
        Dst[2] = (UINT8)( Pixel        & 0xFF);
    }
    else if (Bpp == 2) *(UINT16 *)Dst = (UINT16)Pixel;

    SpinLockReleaseIrq(&GFramebuffer.Lock, F);
    return SUCCESS;
}

INT FramebufferGetPixelRaw(INT32 X, INT32 Y, UINT32 *OutArgb) {
    if (!GFramebuffer.Initialized || !GFramebuffer.BackBuffer || !OutArgb)
        return DEVICE_INVALID;
    if (X < 0 || Y < 0 ||
        X >= (INT32)GFramebuffer.Width || Y >= (INT32)GFramebuffer.Height)
        return INCORRECT_VALUE;

    UINTPTR F = SpinLockAcquireIrq(&GFramebuffer.Lock);

    UINT8 Bpp = GFramebuffer.BytesPerPixel;
    UINT8 *Src = (UINT8 *)GFramebuffer.BackBuffer
               + (USIZE)Y * GFramebuffer.Pitch
               + (USIZE)X * Bpp;

    UINT32 Pixel = 0;
    if (Bpp == 4)      Pixel = *(UINT32 *)Src;
    else if (Bpp == 3) Pixel = ((UINT32)Src[0] << 16) |
                                ((UINT32)Src[1] << 8)  |
                                 (UINT32)Src[2];
    else if (Bpp == 2) Pixel = *(UINT16 *)Src;

    SpinLockReleaseIrq(&GFramebuffer.Lock, F);

    /* Backend stores native pixels; report them as ARGB8888. */
    switch (GFramebuffer.Format) {
    case FB_FORMAT_RGB888:
        *OutArgb = 0xFF000000u | Pixel;
        break;
    case FB_FORMAT_BGR888:
        *OutArgb = 0xFF000000u
                 | ((Pixel & 0x0000FFu) << 16)
                 |  (Pixel & 0x00FF00u)
                 | ((Pixel & 0xFF0000u) >> 16);
        break;
    case FB_FORMAT_RGB565: {
        UINT8 R = (UINT8)((Pixel >> 11) & 0x1F);
        UINT8 G = (UINT8)((Pixel >>  5) & 0x3F);
        UINT8 B = (UINT8)( Pixel        & 0x1F);
        *OutArgb = 0xFF000000u
                 | ((UINT32)((R << 3) | (R >> 2)) << 16)
                 | ((UINT32)((G << 2) | (G >> 4)) <<  8)
                 |  (UINT32)((B << 3) | (B >> 2));
        break;
    }
    default:
        *OutArgb = 0;
        break;
    }

    return SUCCESS;
}

VOID FramebufferClearBackRaw(UINT32 Argb) {
    if (!GFramebuffer.Initialized || !GFramebuffer.BackBuffer) return;

    UINT32 Pixel = ArgbToNative(Argb);
    UINTPTR F = SpinLockAcquireIrq(&GFramebuffer.Lock);
    BackBufferFillRect(0, 0, GFramebuffer.Width, GFramebuffer.Height, Pixel);
    SpinLockReleaseIrq(&GFramebuffer.Lock, F);
}

/* ============================================================================
 * Present — copy back buffer to physical scanout
 * ============================================================================ */

VOID FramebufferSwapBuffers(VOID) {
    if (!GFramebuffer.Initialized) return;
    if (!GFramebuffer.BackBuffer || !GFramebuffer.VirtAddr) return;

    USIZE Total = (USIZE)GFramebuffer.Height * GFramebuffer.Pitch;

    UINTPTR F = SpinLockAcquireIrq(&GFramebuffer.Lock);
    MemCpy(GFramebuffer.VirtAddr, GFramebuffer.BackBuffer, Total);
    SpinLockReleaseIrq(&GFramebuffer.Lock, F);
}

/* ============================================================================
 * Init
 * ============================================================================ */

INT FramebufferInit(UINT64 PhysAddr, UINT32 Width, UINT32 Height,
                    UINT32 Pitch, UINT8 BytesPerPixel) {
    if (!PhysAddr || Width == 0 || Height == 0 || BytesPerPixel == 0)
        RETURN(INCORRECT_VALUE);

    MemSet(&GFramebuffer, 0, sizeof(Framebuffer));

    GFramebuffer.PhysAddr      = PhysAddr;
    GFramebuffer.VirtAddr      = (VOID *)PhysToVirt(PhysAddr);
    GFramebuffer.Width         = Width;
    GFramebuffer.Height        = Height;
    GFramebuffer.Pitch         = Pitch;
    GFramebuffer.Bpp           = BytesPerPixel * 8;
    GFramebuffer.BytesPerPixel = BytesPerPixel;

    if (BytesPerPixel == 4)      GFramebuffer.Format = FB_FORMAT_RGB888;
    else if (BytesPerPixel == 3) GFramebuffer.Format = FB_FORMAT_RGB888;
    else if (BytesPerPixel == 2) GFramebuffer.Format = FB_FORMAT_RGB565;
    else                         GFramebuffer.Format = FB_FORMAT_UNKNOWN;

    SpinLockInit(&GFramebuffer.Lock);

    USIZE BackSize = (USIZE)Height * Pitch;
    GFramebuffer.BackBuffer = MemoryAllocate(BackSize);
    if (!GFramebuffer.BackBuffer) RETURN(NO_MEMORY);
    MemSet(GFramebuffer.BackBuffer, 0, BackSize);

    GFramebuffer.Initialized = TRUE;

    KDriverRegister(KDriverGenerateStruct("Framebuffer", 0, TRUE,
                                           NULLPTR, NULLPTR));

    /* Blank both buffers at startup. */
    FramebufferClearBackRaw(0xFF000000u);
    FramebufferSwapBuffers();

    FramebufferRegisterSysDevice();
    RETURN(SUCCESS);
}

/* ============================================================================
 * Query
 * ============================================================================ */

Framebuffer *FramebufferGet(VOID)             { return &GFramebuffer; }
BOOL         FramebufferIsInitialized(VOID)    { return GFramebuffer.Initialized; }
UINT32       FramebufferGetWidth(VOID)         { return GFramebuffer.Width; }
UINT32       FramebufferGetHeight(VOID)        { return GFramebuffer.Height; }
UINT32       FramebufferGetPitch(VOID)         { return GFramebuffer.Pitch; }
UINT8        FramebufferGetBpp(VOID)           { return GFramebuffer.Bpp; }
UINT8        FramebufferGetBytesPerPixel(VOID) { return GFramebuffer.BytesPerPixel; }
FramebufferPixelFormat FramebufferGetFormat(VOID) { return GFramebuffer.Format; }

/* ============================================================================
 * Color helpers
 * ============================================================================ */

FramebufferColor FramebufferRgb(UINT8 R, UINT8 G, UINT8 B) {
    return (FramebufferColor){R, G, B, 255};
}

FramebufferColor FramebufferHex(UINT32 Hex) {
    return (FramebufferColor){
        (UINT8)((Hex >> 16) & 0xFF),
        (UINT8)((Hex >>  8) & 0xFF),
        (UINT8)( Hex        & 0xFF),
        255
    };
}

/* ============================================================================
 * SysDevice
 * ============================================================================ */

STATIC const CHAR *FramebufferFormatToString(FramebufferPixelFormat Format) {
    switch (Format) {
    case FB_FORMAT_RGB888: return "RGB888";
    case FB_FORMAT_BGR888: return "BGR888";
    case FB_FORMAT_RGB565: return "RGB565";
    default:               return "UNKNOWN";
    }
}

SysDevice *FramebufferRegisterSysDevice(VOID) {
    if (!GFramebuffer.Initialized) return NULLPTR;

    SysDevice *Existing = SysDeviceFind("DISPLAY");
    if (Existing) return Existing;

    SysDevice *Parent = SysDeviceGetRoot();
    if (!Parent) return NULLPTR;

    SysDevice *Display = SysDeviceCreate(Parent,
                                          "DISPLAY",
                                          "Primary framebuffer",
                                          SYSDEV_TYPE_DISPLAY);
    if (!Display) return NULLPTR;

    UINT64 FbSize = (UINT64)GFramebuffer.Pitch * GFramebuffer.Height;
    SysDeviceAddResource(Display, SYSDEV_RES_MMIO,
                         GFramebuffer.PhysAddr, FbSize);

    SysDeviceSetPropU32(Display, "width",  GFramebuffer.Width);
    SysDeviceSetPropU32(Display, "height", GFramebuffer.Height);
    SysDeviceSetPropU32(Display, "pitch",  GFramebuffer.Pitch);
    SysDeviceSetPropU32(Display, "bpp",    GFramebuffer.Bpp);
    SysDeviceSetPropU32(Display, "bytes_per_pixel",
                         GFramebuffer.BytesPerPixel);
    SysDeviceSetProp(Display, "format",
                     FramebufferFormatToString(GFramebuffer.Format));
    SysDeviceSetPropHex(Display, "phys_addr", GFramebuffer.PhysAddr);
    SysDeviceSetPropHex(Display, "virt_addr",
                         (UINT64)(UINTPTR)GFramebuffer.VirtAddr);
    SysDeviceSetPropU64(Display, "size_bytes", FbSize);

    KDriver *Drv = KDriverFindByName("Framebuffer");
    if (Drv) SysDeviceBindDriver(Display, Drv);
    else     SysDeviceSetState(Display, SYSDEV_STATE_ENABLED);

    return Display;
}