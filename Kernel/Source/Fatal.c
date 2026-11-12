#include <Drivers/Framebuffer.h>
#include <Lib/String.h>
#include <FontAccess.h>
#include <Mem/Paging.h>
#include <Asm/Cpu.h>
#include <Fatal.h>
#include <Rgb.h>
#include <Smp.h>

#define MAX_FRAMES  32

EXTERN(Framebuffer, GFramebuffer);
volatile UINT32 GPanicActive = 0;

STATIC VOID ATTRIBUTE(noreturn) PanicHaltForever(VOID) {
    for (;;) asm volatile ("cli; hlt" ::: "memory");
    __builtin_unreachable();
}

/* ============================================================================
 * Raw panic drawing — writes directly into the physical scanout buffer.
 *
 * Rationale: Fatal.c must work even when GDL, WM, the back buffer or the
 * framebuffer spinlock are unusable. We therefore bypass all of them and
 * paint into GFramebuffer.VirtAddr (the physical MMIO window).
 *
 * Pixels written here are converted to the hardware-native format using
 * GFramebuffer.Format, so RGB888 / BGR888 / RGB565 all display correctly.
 *
 * No locking: a panic may fire from inside the framebuffer lock itself,
 * and taking it again would deadlock.
 * ============================================================================ */

STATIC INLINE UINT32 PanicConvertColor(UINT32 Argb) {
    UINT8 R = (UINT8)((Argb >> 16) & 0xFF);
    UINT8 G = (UINT8)((Argb >>  8) & 0xFF);
    UINT8 B = (UINT8)( Argb        & 0xFF);

    switch (GFramebuffer.Format) {
    case FB_FORMAT_RGB888:
        return ((UINT32)R << 16) | ((UINT32)G << 8) | B;
    case FB_FORMAT_BGR888:
        return ((UINT32)B << 16) | ((UINT32)G << 8) | R;
    case FB_FORMAT_RGB565:
        return ((UINT32)(R >> 3) << 11) |
               ((UINT32)(G >> 2) << 5)  |
                (UINT32)(B >> 3);
    default:
        return 0;
    }
}

STATIC INLINE BOOL PanicFbUsable(VOID) {
    return GFramebuffer.Initialized
        && GFramebuffer.VirtAddr
        && GFramebuffer.Width > 0
        && GFramebuffer.Height > 0
        && GFramebuffer.BytesPerPixel >= 2
        && GFramebuffer.BytesPerPixel <= 4;
}

STATIC INLINE VOID PanicPutPixel(UINT32 X, UINT32 Y, UINT32 Argb) {
    if (!PanicFbUsable()) return;
    if (X >= GFramebuffer.Width || Y >= GFramebuffer.Height) return;

    UINT32 Pixel = PanicConvertColor(Argb);
    UINT8 *Dst = (UINT8 *)GFramebuffer.VirtAddr
               + (USIZE)Y * GFramebuffer.Pitch
               + (USIZE)X * GFramebuffer.BytesPerPixel;

    switch (GFramebuffer.BytesPerPixel) {
    case 4:
        *(volatile UINT32 *)Dst = Pixel;
        break;
    case 3:
        Dst[0] = (UINT8)(Pixel & 0xFF);
        Dst[1] = (UINT8)((Pixel >> 8) & 0xFF);
        Dst[2] = (UINT8)((Pixel >> 16) & 0xFF);
        break;
    case 2:
        *(volatile UINT16 *)Dst = (UINT16)Pixel;
        break;
    }
}

STATIC VOID PanicDrawChar(UINT32 X, UINT32 Y, CHAR C, UINT32 Fg, UINT32 Bg) {
    const UINT8 (*Glyph)[16] = FontGetGlyph(C);
    if (!Glyph) return;

    for (UINT8 Row = 0; Row < FONT_HEIGHT; Row++) {
        UINT8 Bits = (*Glyph)[Row];
        for (UINT8 Col = 0; Col < FONT_WIDTH; Col++) {
            UINT32 Pixel = (Bits & (0x80 >> Col)) ? Fg : Bg;
            PanicPutPixel(X + Col, Y + Row, Pixel);
        }
    }
}

STATIC UINT32 PanicX = 0;
STATIC UINT32 PanicY = 0;
STATIC UINT32 PanicFg = 0;
STATIC UINT32 PanicBg = 0;

STATIC VOID PanicClearScreen(UINT32 Argb) {
    if (!PanicFbUsable()) return;

    UINT32 Pixel = PanicConvertColor(Argb);
    UINT8 *Base = (UINT8 *)GFramebuffer.VirtAddr;
    USIZE TotalBytes = (USIZE)GFramebuffer.Height * GFramebuffer.Pitch;

    switch (GFramebuffer.BytesPerPixel) {
    case 4: {
        volatile UINT32 *P = (volatile UINT32 *)Base;
        USIZE Count = TotalBytes / 4;
        for (USIZE I = 0; I < Count; I++) P[I] = Pixel;
        break;
    }
    case 3: {
        UINT8 R = (UINT8)((Pixel >> 16) & 0xFF);
        UINT8 G = (UINT8)((Pixel >>  8) & 0xFF);
        UINT8 B = (UINT8)( Pixel        & 0xFF);
        for (USIZE I = 0; I + 2 < TotalBytes; I += 3) {
            Base[I + 0] = R;
            Base[I + 1] = G;
            Base[I + 2] = B;
        }
        break;
    }
    case 2: {
        volatile UINT16 *P = (volatile UINT16 *)Base;
        USIZE Count = TotalBytes / 2;
        for (USIZE I = 0; I < Count; I++) P[I] = (UINT16)Pixel;
        break;
    }
    }

    PanicX = 0;
    PanicY = 0;
}

STATIC VOID PanicNewline(VOID) {
    PanicX = 0;
    PanicY += FONT_HEIGHT;
    if (PanicY + FONT_HEIGHT > GFramebuffer.Height) {
        PanicClearScreen(PanicBg);
    }
}

STATIC VOID PanicPutChar(CHAR C) {
    if (C == '\n') { PanicNewline(); return; }
    if (C == '\r') { PanicX = 0; return; }
    if (C == '\t') { PanicX = (PanicX + 8) & ~7u; return; }
    if (C == '\b') {
        if (PanicX >= 8) PanicX -= 8;
        return;
    }

    if (PanicX + FONT_WIDTH > GFramebuffer.Width) PanicNewline();

    PanicDrawChar(PanicX, PanicY, C, PanicFg, PanicBg);
    PanicX += FONT_WIDTH;
}

STATIC VOID PanicPutString(const CHAR *S) {
    if (!S) return;
    while (*S) PanicPutChar(*S++);
}

STATIC VOID PanicPutHex(UINT64 V) {
    CHAR Buf[17];
    Buf[16] = '\0';
    const CHAR *H = "0123456789ABCDEF";
    for (INT I = 15; I >= 0; I--) { Buf[I] = H[V & 0xF]; V >>= 4; }
    PanicPutString(Buf);
}

STATIC VOID PanicPutDec(UINT64 V) {
    CHAR Buf[24];
    INT Pos = 23;
    Buf[Pos] = '\0';
    if (V == 0) { Buf[--Pos] = '0'; }
    else while (V) { Buf[--Pos] = '0' + (V % 10); V /= 10; }
    PanicPutString(Buf + Pos);
}

/* ============================================================================
 * Registers / stack
 * ============================================================================ */

STATIC INLINE UINT32 PanicColorPixel(UINT8 R, UINT8 G, UINT8 B) {
    return 0xFF000000u | ((UINT32)R << 16) | ((UINT32)G << 8) | B;
}

STATIC VOID PanicUnwindSafe(UINTPTR *Buffer, USIZE MaxFrames, UINTPTR Rip, UINTPTR Rbp) {
    USIZE Count = 0;
    UINT64 *Root = PagingGetKernelRoot();
    if (Count < MaxFrames) Buffer[Count++] = Rip;

    while (Count < MaxFrames && Rbp > 0x1000 && (Rbp & 0x7) == 0) {
        if (!Root) break;
        if (!PagingLookupVirt(Root, Rbp)) break;
        if (!PagingLookupVirt(Root, Rbp + 8)) break;

        UINTPTR NextRip = *(volatile UINTPTR *)(Rbp + 8);
        UINTPTR NextRbp = *(volatile UINTPTR *)(Rbp);

        if (NextRip == 0) break;
        Buffer[Count++] = NextRip;
        if (NextRbp == Rbp) break;
        Rbp = NextRbp;
    }
    while (Count < MaxFrames) Buffer[Count++] = 0;
}

/* ============================================================================
 * Panic show
 * ============================================================================ */

STATIC VOID PanicShow(const CHAR *Title,
                      const CHAR *File, INT Line, const CHAR *Func,
                      InterruptFrame *Frame,
                      UINTPTR FallbackRip) {
    LocalInterruptsDisable();

    PanicBg = PanicColorPixel(0, 0, 0);
    PanicFg = PanicColorPixel(200, 200, 200);
    PanicClearScreen(PanicBg);

    UINT32 Red   = PanicColorPixel(255, 60, 60);
    UINT32 Gray  = PanicColorPixel(190, 190, 190);
    UINT32 Blue  = PanicColorPixel(120, 200, 255);

    PanicFg = Red;
    PanicPutString("KERNEL PANIC: ");
    PanicPutString(Title ? Title : "(unknown)");
    PanicPutChar('\n');

    PanicFg = Gray;
    PanicPutString("  at ");
    PanicPutString(File ? File : "?");
    PanicPutChar(':');
    PanicPutDec((UINT64)(INT64)Line);
    PanicPutString("  ");
    PanicPutString(Func ? Func : "?");
    PanicPutChar('\n');

    PanicFg = Blue;
    PanicPutString("[REG]\n");
    PanicFg = Gray;

    UINTPTR Rip = 0, Rbp = 0;

    if (Frame) {
        Rip = Frame->RIP;
        Rbp = Frame->RBP;

        PanicPutString("RAX="); PanicPutHex(Frame->RAX);
        PanicPutString(" RBX="); PanicPutHex(Frame->RBX);
        PanicPutString(" RCX="); PanicPutHex(Frame->RCX);
        PanicPutString(" RDX="); PanicPutHex(Frame->RDX);
        PanicPutChar('\n');
        PanicPutString("RSI="); PanicPutHex(Frame->RSI);
        PanicPutString(" RDI="); PanicPutHex(Frame->RDI);
        PanicPutString(" RBP="); PanicPutHex(Frame->RBP);
        PanicPutString(" RSP="); PanicPutHex(Frame->RSP);
        PanicPutChar('\n');
        PanicPutString("R8 ="); PanicPutHex(Frame->R8);
        PanicPutString(" R9 ="); PanicPutHex(Frame->R9);
        PanicPutString(" R10="); PanicPutHex(Frame->R10);
        PanicPutString(" R11="); PanicPutHex(Frame->R11);
        PanicPutChar('\n');
        PanicPutString("R12="); PanicPutHex(Frame->R12);
        PanicPutString(" R13="); PanicPutHex(Frame->R13);
        PanicPutString(" R14="); PanicPutHex(Frame->R14);
        PanicPutString(" R15="); PanicPutHex(Frame->R15);
        PanicPutChar('\n');
        PanicPutString("RIP="); PanicPutHex(Frame->RIP);
        PanicPutString(" FLG="); PanicPutHex(Frame->RFLAGS);
        PanicPutString(" CS ="); PanicPutHex(Frame->CS);
        PanicPutString(" SS ="); PanicPutHex(Frame->SS);
        PanicPutChar('\n');
        if (Frame->ErrorCode != 0xFFFFFFFF) {
            PanicPutString("ERR="); PanicPutHex(Frame->ErrorCode);
            PanicPutChar('\n');
        }
    } else {
        Rip = FallbackRip;
        Rbp = GetRbp();
        PanicPutString("RIP="); PanicPutHex(FallbackRip);
        PanicPutString(" RBP="); PanicPutHex(GetRbp());
        PanicPutChar('\n');
    }

    PanicFg = Blue;
    PanicPutString("[CR]\n");
    PanicFg = Gray;
    PanicPutString("CR0="); PanicPutHex(ReadCr0());
    PanicPutString(" CR2="); PanicPutHex(ReadCr2());
    PanicPutString(" CR3="); PanicPutHex(ReadCr3());
    PanicPutString(" CR4="); PanicPutHex(ReadCr4());
    PanicPutChar('\n');

    PanicFg = Blue;
    PanicPutString("[STACK]\n");
    PanicFg = Gray;

    UINTPTR Frames[MAX_FRAMES];
    PanicUnwindSafe(Frames, MAX_FRAMES, Rip, Rbp);

    for (UINT32 I = 0; I < MAX_FRAMES; I++) {
        if (Frames[I] == 0) break;
        PanicPutString("  [");
        PanicPutDec(I);
        PanicPutString("] ");
        PanicPutHex(Frames[I]);
        PanicPutChar('\n');
    }

    PanicFg = Red;
    PanicPutString("\nSYSTEM HALTED\n");
    PanicFg = Gray;

    /*
     * No final MemCpy needed: every pixel was written straight to the
     * physical scanout at GFramebuffer.VirtAddr. The back buffer and the
     * GDL compositor are intentionally bypassed so that a later
     * GdlPresent() cannot overwrite the panic screen.
     */
}

/* ============================================================================
 * Public API
 * ============================================================================ */

VOID FatalWithFrame(const CHAR *Message, InterruptFrame *Frame,
                    const CHAR *File, INT Line, const CHAR *Func) {
    UINT32 Old = __sync_lock_test_and_set(&GPanicActive, 1);
    if (Old) PanicHaltForever();

    GPanicActive = 1;

    StopOtherCpus();

    PanicShow(Message, File, Line, Func, Frame, 0);

    PanicHaltForever();
}

VOID FatalImpl(const CHAR *Message, const CHAR *File, INT Line,
               const CHAR *Func, UINTPTR CallerRip) {
    UINT32 Old = __sync_lock_test_and_set(&GPanicActive, 1);
    if (Old) PanicHaltForever();

    GPanicActive = 1;

    StopOtherCpus();

    PanicShow(Message, File, Line, Func, NULLPTR, CallerRip);

    PanicHaltForever();
}