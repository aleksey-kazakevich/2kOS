#pragma once

#include <SysDevice.h>
#include <SpinLock.h>
#include <Types.h>
#include <Rgb.h>

/*
 * ============================================================================
 * Framebuffer — raw pixel access to the physical display buffer.
 *
 * After the GDL migration the framebuffer no longer owns layers, dirty
 * rectangles, or a compositor. It is a pure rendering backend:
 *
 *   - one scanout buffer  (VirtAddr = HHDM(PhysAddr))
 *   - one back buffer     (BackBuffer, same geometry, heap allocated)
 *   - raw fill / blit / pixel helpers that operate on the back buffer
 *   - FramebufferSwapBuffers() copies BackBuffer into the scanout
 *
 * Everything above (compositing, layer stacking, dirty tracking) lives
 * in the GPU Driver Layer (Gdl). Consumers that want to draw must go
 * through Gdl, not through this header.
 * ============================================================================
 */

typedef enum {
    FB_FORMAT_RGB888,
    FB_FORMAT_BGR888,
    FB_FORMAT_RGB565,
    FB_FORMAT_UNKNOWN
} FramebufferPixelFormat;

typedef struct {
    UINT8 R;
    UINT8 G;
    UINT8 B;
    UINT8 A;
} FramebufferColor;

#define FB_RGB(R, G, B)     ((FramebufferColor){(R), (G), (B), 255})
#define FB_RGBA(R, G, B, A) ((FramebufferColor){(R), (G), (B), (A)})

#define FONT_HEIGHT     16
#define FONT_WIDTH      8
#define FONT_LINE_SPACING 0
#define FONT_LINE_HEIGHT (FONT_HEIGHT + FONT_LINE_SPACING)

/* ============================================================================
 * Backend state
 * ============================================================================ */

typedef struct {
    UINT64 PhysAddr;         /* physical address of the scanout buffer      */
    VOID  *VirtAddr;         /* HHDM pointer to the scanout                 */
    VOID  *BackBuffer;       /* HHDM pointer to the back buffer             */

    UINT32 Width;
    UINT32 Height;
    UINT32 Pitch;
    UINT8  Bpp;
    UINT8  BytesPerPixel;
    FramebufferPixelFormat Format;

    BOOL     Initialized;
    SpinLock Lock;
} Framebuffer;

/* ============================================================================
 * Init / query
 * ============================================================================ */

INT  FramebufferInit(UINT64 PhysAddr, UINT32 Width, UINT32 Height,
                     UINT32 Pitch, UINT8 BytesPerPixel);
VOID InitFramebuffer(VOID);
Framebuffer *FramebufferGet(VOID);

BOOL   FramebufferIsInitialized(VOID);
UINT32 FramebufferGetWidth(VOID);
UINT32 FramebufferGetHeight(VOID);
UINT32 FramebufferGetPitch(VOID);
UINT8  FramebufferGetBpp(VOID);
UINT8  FramebufferGetBytesPerPixel(VOID);
FramebufferPixelFormat FramebufferGetFormat(VOID);

/* ============================================================================
 * Raw access — operates on the back buffer.
 *
 * These functions are called by Gdl's SoftFb backend. Application code
 * must NOT call them directly; draw through Gdl instead.
 *
 * Argb is always 0xAARRGGBB (independent of the native pixel format).
 * Pixels with A == 0 are treated as "skip" by Blit (the target keeps
 * whatever it had before — this is what GDL expects from a transparent
 * blit). FillRect ignores alpha and writes the color unconditionally.
 * ============================================================================ */

UINT32 ColorToPixel(FramebufferColor C);

INT FramebufferFillRectRaw(INT32 X, INT32 Y, UINT32 W, UINT32 H, UINT32 Argb);
INT FramebufferBlitRaw    (INT32 X, INT32 Y, UINT32 W, UINT32 H, CONST UINT32 *Src);
INT FramebufferPutPixelRaw(INT32 X, INT32 Y, UINT32 Argb);
INT FramebufferGetPixelRaw(INT32 X, INT32 Y, UINT32 *OutArgb);

/* Copy BackBuffer to the physical scanout buffer. */
VOID FramebufferSwapBuffers(VOID);

/* Clear the back buffer with a single ARGB color (no clipping). */
VOID FramebufferClearBackRaw(UINT32 Argb);

/* ============================================================================
 * Color helpers
 * ============================================================================ */

FramebufferColor FramebufferRgb(UINT8 R, UINT8 G, UINT8 B);
FramebufferColor FramebufferHex(UINT32 Hex);

/* ============================================================================
 * SysDevice
 * ============================================================================ */

SysDevice *FramebufferRegisterSysDevice(VOID);