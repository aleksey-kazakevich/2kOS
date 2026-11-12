#include <Drivers/Framebuffer.h>
#include <Limine/LimineParse.h>
#include <Limine/limine.h>
#include <Types.h>

VOID InitFramebuffer(VOID) {
    if (!LimineFramebufferAvailable()) return;

    struct limine_framebuffer *Fb = LimineGetFramebuffer();
    if (!Fb || !Fb->address) return;

    UINT64 HhdmOffset = LimineGetHHDMOffset();
    UINT64 RawAddr    = (UINT64)Fb->address;
    UINT64 PhysAddr   = (RawAddr >= HhdmOffset) ? (RawAddr - HhdmOffset)
                                                : RawAddr;

    UINT8 BytesPerPixel = (UINT8)((Fb->bpp + 7) / 8);
    if (BytesPerPixel == 0 || BytesPerPixel > 4) BytesPerPixel = 4;

    FramebufferInit(PhysAddr, Fb->width, Fb->height, Fb->pitch,
                    BytesPerPixel);
}