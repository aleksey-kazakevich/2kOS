#include <Drivers/Framebuffer.h>
#include <Limine/LimineParse.h>
#include <Lib/StdArg.h>
#include <Lib/String.h>
#include <FontAccess.h>
#include <Mem/Paging.h>
#include <Lib/StdIo.h>
#include <Asm/Cpu.h>
#include <Fatal.h>
#include <Rgb.h>
#include <Smp.h>

#define MAX_FRAMES  32

EXTERN(Framebuffer, GFramebuffer);
VOLATILE UINT32 GPanicActive = 0;

/* ============================================================================
 * Bug check table — maps panic message to Windows-style name and vector
 * ========================================================================== */
typedef struct {
    CONST CHAR *Msg;
    CONST CHAR *Name;
    UINT32      Vector;
} BugCheck;

STATIC CONST BugCheck GBugChecks[] = {
    { "page fault",           "PAGE_FAULT_IN_NONPAGED_AREA",   14 },
    { "general protection",   "KERNEL_MODE_EXCEPTION_NOT_HANDLED", 13 },
    { "double fault",         "DOUBLE_FAULT",                   8 },
    { "invalid opcode",       "INVALID_OPCODE",                   6 },
    { "divide error",         "DIVIDE_BY_ZERO",                   0 },
    { NULLPTR, NULLPTR, 0xFFFFFFFFu }
};

STATIC CONST BugCheck *PanicLookupBug(CONST CHAR *Msg) {
    if (!Msg) return NULLPTR;
    for (INT I = 0; GBugChecks[I].Msg; I++) {
        if (StrCaseCmp(Msg, GBugChecks[I].Msg) == 0)
            return &GBugChecks[I];
    }
    return NULLPTR;
}

STATIC VOID ATTRIBUTE(noreturn) PanicHaltForever(VOID) {
    for (;;)
        asm VOLATILE ("cli; hlt" ::: "memory");
    __builtin_unreachable();
}

/* ============================================================================
 * Raw panic drawing
 * ========================================================================== */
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
    case 4: *(VOLATILE UINT32 *)Dst = Pixel; break;
    case 3:
        Dst[0] = (UINT8)(Pixel & 0xFF);
        Dst[1] = (UINT8)((Pixel >> 8) & 0xFF);
        Dst[2] = (UINT8)((Pixel >> 16) & 0xFF);
        break;
    case 2: *(VOLATILE UINT16 *)Dst = (UINT16)Pixel; break;
    }
}

STATIC VOID PanicDrawChar(UINT32 X, UINT32 Y, CHAR C, UINT32 Fg, UINT32 Bg) {
    CONST UINT8 (*Glyph)[16] = FontGetGlyph(C);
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
STATIC UINT32 GBsodCols = 80;
STATIC UINT32 GBsodMaxY = 0;
STATIC BOOL   GBsodFull = FALSE;

STATIC VOID PanicClearScreen(UINT32 Argb) {
    if (!PanicFbUsable()) return;

    UINT32 Pixel = PanicConvertColor(Argb);
    UINT8 *Base = (UINT8 *)GFramebuffer.VirtAddr;
    USIZE TotalBytes = (USIZE)GFramebuffer.Height * GFramebuffer.Pitch;

    switch (GFramebuffer.BytesPerPixel) {
    case 4: {
        VOLATILE UINT32 *P = (VOLATILE UINT32 *)Base;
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
        VOLATILE UINT16 *P = (VOLATILE UINT16 *)Base;
        USIZE Count = TotalBytes / 2;
        for (USIZE I = 0; I < Count; I++) P[I] = (UINT16)Pixel;
        break;
    }
    }

    PanicX = 0;
    PanicY = 0;
    GBsodFull = FALSE;
}

STATIC VOID PanicNewline(VOID) {
    PanicX = 0;
    PanicY += FONT_HEIGHT;
    if (PanicY + FONT_HEIGHT > GBsodMaxY) GBsodFull = TRUE;
}

STATIC VOID PanicPutChar(CHAR C) {
    if (GBsodFull) return;
    if (C == '\n') { PanicNewline(); return; }
    if (C == '\r') { PanicX = 0; return; }
    if (C == '\t') { PanicX = (PanicX + 8) & ~7u; return; }
    if (C == '\b') {
        if (PanicX >= FONT_WIDTH) PanicX -= FONT_WIDTH;
        return;
    }
    if (PanicX + FONT_WIDTH > (GFramebuffer.Width - FONT_WIDTH))
        PanicNewline();
    if (GBsodFull) return;
    PanicDrawChar(PanicX, PanicY, C, PanicFg, PanicBg);
    PanicX += FONT_WIDTH;
}

STATIC VOID PanicPutString(CONST CHAR *S) {
    if (!S) return;
    while (*S) PanicPutChar(*S++);
}

STATIC VOID PanicPrintf(CONST CHAR *Fmt, ...) {
    CHAR Buf[256];
    VA_LIST Args;
    VaStart(Args, Fmt);
    INT N = VsnPrintf(Buf, sizeof(Buf), Fmt, Args);
    VaEnd(Args);
    if (N > 0) PanicPutString(Buf);
}

STATIC VOID PanicPutHex(UINT64 V) {
    CHAR Buf[17];
    Buf[16] = '\0';
    CONST CHAR *H = "0123456789ABCDEF";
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

/* Word-wrapped paragraph printer, XP-style (80 columns) */
STATIC VOID PanicPutWrapped(CONST CHAR *S, UINT32 Indent) {
    if (!S) return;
    UINT32 StartX = Indent * FONT_WIDTH;
    PanicX = StartX;
    CONST CHAR *P = S;
    while (*P) {
        while (*P == ' ') P++;
        if (!*P) break;
        CONST CHAR *Word = P;
        UINT32 WLen = 0;
        while (P[WLen] && P[WLen] != ' ') WLen++;
        UINT32 WordPx = WLen * FONT_WIDTH;
        if (PanicX + WordPx > (GBsodCols * FONT_WIDTH) && PanicX > StartX) {
            PanicNewline();
            PanicX = StartX;
        }
        if (GBsodFull) return;
        for (UINT32 I = 0; I < WLen; I++) PanicPutChar(Word[I]);
        PanicX += FONT_WIDTH;
        P += WLen;
    }
    PanicNewline();
}

/* ============================================================================
 * Decoders
 * ========================================================================== */
STATIC INLINE UINT32 SelRPL(UINT64 S)  { return (UINT32)(S & 3); }
STATIC INLINE UINT32 SelTI(UINT64 S)   { return (UINT32)((S >> 2) & 1); }
STATIC INLINE UINT32 SelIndex(UINT64 S){ return (UINT32)(S >> 3); }

STATIC VOID PanicPutSelector(CONST CHAR *Label, UINT64 Sel) {
    if (Sel == 0) {
        PanicPrintf("  %s = 0x0000 (NULL selector)\n", Label);
        return;
    }
    PanicPrintf("  %s = 0x%04X  (GDT/LDT index %u, table %s, RPL %u)\n",
                Label, (UINT32)Sel, SelIndex(Sel),
                SelTI(Sel) ? "LDT" : "GDT", SelRPL(Sel));
}

STATIC VOID PanicDecodePageFault(UINT64 Err, UINT64 Cr2) {
    BOOL P    = (Err & 1) != 0;
    BOOL W    = (Err & 2) != 0;
    BOOL U    = (Err & 4) != 0;
    BOOL RSVD = (Err & 8) != 0;
    BOOL ID   = (Err & 16) != 0;
    PanicPrintf("  error code: P=%u W=%u U=%u RSVD=%u ID=%u\n",
                P ? 1 : 0, W ? 1 : 0, U ? 1 : 0, RSVD ? 1 : 0, ID ? 1 : 0);
    PanicPrintf("  faulting address (CR2): 0x");
    PanicPutHex(Cr2);
    PanicPutChar('\n');
    PanicPrintf("  %s-mode access, %s, %s\n",
                U ? "user" : "supervisor",
                W ? "write" : "read",
                ID ? "instruction fetch" : "data access");
    if (!P)
        PanicPutString("  page not present: the PTE was missing or had P=0.\n");
    else
        PanicPutString("  protection violation: access rights did not match the PTE.\n");
    if (RSVD)
        PanicPutString("  a reserved PTE bit was set (corrupted page table?).\n");
    if (Cr2 < 0x1000)
        PanicPutString("  LIKELY CAUSE: NULL pointer dereference.\n");
    else if (Cr2 >= 0xFFFF800000000000ULL)
        PanicPutString("  fault address is in the kernel half.\n");
    else if (Cr2 >= 0x0000800000000000ULL && Cr2 < 0xFFFF800000000000ULL)
        PanicPutString("  fault address is in the non-canonical hole.\n");
}

STATIC VOID PanicDecodeGeneralProtection(UINT64 Err, UINT64 Rip) {
    if (Err == 0) {
        PanicPutString("  no selector reported (null CS/SS load, or far transfer).\n");
    } else {
        PanicPrintf("  selector: 0x%04X  (index %u, %s, RPL %u)\n",
                    (UINT32)Err, SelIndex(Err),
                    SelTI(Err) ? "LDT" : "GDT", SelRPL(Err));
        if (SelIndex(Err) >= 7)
            PanicPutString("  selector index is beyond the 2kOS GDT (7 entries).\n");
    }
    PanicPrintf("  faulting instruction at 0x");
    PanicPutHex(Rip);
    PanicPutChar('\n');
}

STATIC VOID PanicDecodeRflags(UINT64 F) {
    PanicPrintf("  RFLAGS=0x");
    PanicPutHex(F);
    PanicPrintf("  IF=%u IOPL=%u DF=%u OF=%u SF=%u ZF=%u PF=%u CF=%u\n",
                (F >> 9) & 1, (UINT32)((F >> 12) & 3), (F >> 10) & 1,
                (F >> 11) & 1, (F >> 7) & 1, (F >> 6) & 1,
                (F >> 4) & 1, F & 1);
}

STATIC VOID PanicDecodeControl(UINT64 C0, UINT64 C4) {
    PanicPrintf("  CR0: PE=%u PG=%u WP=%u AM=%u NE=%u TS=%u EM=%u MP=%u\n",
                (C0) & 1, (C0 >> 31) & 1, (C0 >> 16) & 1, (C0 >> 18) & 1,
                (C0 >> 5) & 1, (C0 >> 3) & 1, (C0 >> 2) & 1, (C0 >> 1) & 1);
    PanicPrintf("  CR4: PSE=%u PAE=%u PGE=%u OSFXSR=%u OSXMMEXCPT=%u "
                "SMEP=%u SMAP=%u UMIP=%u\n",
                (C4 >> 4) & 1, (C4 >> 5) & 1, (C4 >> 7) & 1,
                (C4 >> 9) & 1, (C4 >> 10) & 1, (C4 >> 20) & 1,
                (C4 >> 21) & 1, (C4 >> 3) & 1);
}

/* ============================================================================
 * Stack unwind
 * ========================================================================== */
STATIC VOID PanicUnwindSafe(UINTPTR *Buffer, USIZE MaxFrames,
                            UINTPTR Rip, UINTPTR Rbp) {
    USIZE Count = 0;
    UINT64 *Root = PagingGetKernelRoot();
    if (Count < MaxFrames) Buffer[Count++] = Rip;
    while (Count < MaxFrames && Rbp > 0x1000 && (Rbp & 0x7) == 0) {
        if (!Root) break;
        if (!PagingLookupVirt(Root, Rbp)) break;
        if (!PagingLookupVirt(Root, Rbp + 8)) break;
        UINTPTR NextRip = *(VOLATILE UINTPTR *)(Rbp + 8);
        UINTPTR NextRbp = *(VOLATILE UINTPTR *)(Rbp);
        if (NextRip == 0) break;
        Buffer[Count++] = NextRip;
        if (NextRbp == Rbp) break;
        Rbp = NextRbp;
    }
    while (Count < MaxFrames) Buffer[Count++] = 0;
}

/* ============================================================================
 * BSOD renderer
 * ========================================================================== */
STATIC INLINE UINT32 PanicColorPixel(UINT8 R, UINT8 G, UINT8 B) {
    return 0xFF000000u | ((UINT32)R << 16) | ((UINT32)G << 8) | B;
}

STATIC VOID PanicShow(CONST CHAR *Title,
                      CONST CHAR *File, INT Line, CONST CHAR *Func,
                      InterruptFrame *Frame,
                      UINTPTR FallbackRip) {
    LocalInterruptsDisable();

    /* XP palette: blue background, white text, dim gray for dumps. */
    UINT32 Blue  = PanicColorPixel(0, 0, 170);
    UINT32 White = PanicColorPixel(255, 255, 255);
    UINT32 Dim   = PanicColorPixel(200, 200, 220);
    PanicBg = Blue;
    PanicFg = White;
    PanicClearScreen(Blue);

    GBsodCols = (GFramebuffer.Width  / FONT_WIDTH) - 2;
    if (GBsodCols > 80) GBsodCols = 80;
    GBsodMaxY = GFramebuffer.Height - FONT_HEIGHT;

    CONST BugCheck *Bug = PanicLookupBug(Title);
    UINT64 Err = Frame ? Frame->ErrorCode : 0xFFFFFFFFu;
    UINTPTR Rip = Frame ? Frame->RIP : FallbackRip;
    UINTPTR Rsp = Frame ? Frame->RSP : 0;
    UINT64 Cr2 = ReadCr2();

    /* ---- Header ---- */
    PanicPutWrapped("A problem has been detected and 2kOS has been shut "
                    "down to prevent damage to your computer.", 0);
    PanicPutChar('\n');
    PanicPutString("The system was halted while handling the following error:\n");
    PanicPrintf("    %s", Title ? Title : "(unknown)");
    if (File) PanicPrintf("  at %s:%d %s", File, Line, Func ? Func : "");
    PanicPutChar('\n');
    if (Bug) {
        PanicPrintf("    Bug check: %s   (exception vector 0x%02X)\n",
                    Bug->Name, Bug->Vector);
    } else {
        PanicPutString("    Bug check: UNKNOWN_EXCEPTION\n");
    }
    PanicPutChar('\n');

    PanicPutWrapped("If this is the first time you have seen this stop error "
                    "screen, restart your computer. If this screen appears again, follow "
                    "these steps: check to make sure any new hardware or software is "
                    "properly installed. If problems continue, disable or remove any newly "
                    "installed hardware or software.", 0);
    PanicPutChar('\n');

    /* ---- Technical information ---- */
    PanicPutString("Technical information:\n");
    PanicPrintf("*** STOP: 0x%08X (0x", Bug ? Bug->Vector : 0);
    PanicPutHex(Err == 0xFFFFFFFFu ? 0 : Err);
    PanicPrintf(",0x"); PanicPutHex(Rip);
    PanicPrintf(",0x"); PanicPutHex(Rsp);
    PanicPrintf(",0x"); PanicPutHex(Cr2);
    PanicPutString(")\n");

    UINT64 KBase = LimineGetKernelVirtualBase();
    PanicPrintf("*** %s - Address 0x", Bug ? Bug->Name : "UNKNOWN");
    PanicPutHex(Rip);
    PanicPrintf(" base at 0x");
    PanicPutHex(KBase);
    if (Rip >= KBase) PanicPrintf(", offset +0x");
    if (Rip >= KBase) PanicPutHex(Rip - KBase);
    PanicPutString("\n\n");

    /* ---- Fault analysis ---- */
    PanicPutString("Fault analysis:\n");
    UINT32 Vec = Bug ? Bug->Vector : 0xFFFFFFFFu;
    if (Vec == 14 && Err != 0xFFFFFFFFu) {
        PanicDecodePageFault(Err, Cr2);
    } else if (Vec == 13 && Err != 0xFFFFFFFFu) {
        PanicDecodeGeneralProtection(Err, Rip);
    } else if (Vec == 8) {
        PanicPutString("  double fault: a fault occurred while delivering a "
                       "previous fault (stack overflow or bad IST?).\n");
    } else if (Vec == 6 && Frame) {
        PanicPutString("  invalid opcode bytes at RIP: ");
        PanicPutString("<unreadable>\n");
    } else if (Vec == 0) {
        PanicPutString("  divide error: DIV/IDIV with divisor 0 or overflow.\n");
    } else if (Frame) {
        PanicPrintf("  error code: 0x%016llX\n", Err);
    }
    if (Frame) {
        PanicPutSelector("CS", Frame->CS);
        PanicPutSelector("SS", Frame->SS);
        if (SelRPL(Frame->CS) == 3)
            PanicPutString("  fault occurred in USER mode (ring 3).\n");
        else
            PanicPutString("  fault occurred in KERNEL mode (ring 0).\n");
        PanicDecodeRflags(Frame->RFLAGS);
        PanicDecodeControl(ReadCr0(), ReadCr4());
    }
    PanicPutChar('\n');

    /* ---- Registers ---- */
    PanicFg = Dim;
    PanicPutString("*** Registers:\n");
    if (Frame) {
        PanicPrintf("  RAX=0x"); PanicPutHex(Frame->RAX);
        PanicPrintf("  RBX=0x"); PanicPutHex(Frame->RBX);
        PanicPrintf("  RCX=0x"); PanicPutHex(Frame->RCX);
        PanicPutChar('\n');
        PanicPrintf("  RDX=0x"); PanicPutHex(Frame->RDX);
        PanicPrintf("  RSI=0x"); PanicPutHex(Frame->RSI);
        PanicPrintf("  RDI=0x"); PanicPutHex(Frame->RDI);
        PanicPutChar('\n');
        PanicPrintf("  RBP=0x"); PanicPutHex(Frame->RBP);
        PanicPrintf("  RSP=0x"); PanicPutHex(Frame->RSP);
        PanicPrintf("  RIP=0x"); PanicPutHex(Frame->RIP);
        PanicPutChar('\n');
        PanicPrintf("  R8 =0x"); PanicPutHex(Frame->R8);
        PanicPrintf("  R9 =0x"); PanicPutHex(Frame->R9);
        PanicPrintf("  R10=0x"); PanicPutHex(Frame->R10);
        PanicPutChar('\n');
        PanicPrintf("  R11=0x"); PanicPutHex(Frame->R11);
        PanicPrintf("  R12=0x"); PanicPutHex(Frame->R12);
        PanicPrintf("  R13=0x"); PanicPutHex(Frame->R13);
        PanicPutChar('\n');
        PanicPrintf("  R14=0x"); PanicPutHex(Frame->R14);
        PanicPrintf("  R15=0x"); PanicPutHex(Frame->R15);
        PanicPutChar('\n');
        PanicPrintf("  CR0=0x"); PanicPutHex(ReadCr0());
        PanicPrintf("  CR2=0x"); PanicPutHex(Cr2);
        PanicPrintf("  CR3=0x"); PanicPutHex(ReadCr3());
        PanicPutChar('\n');
    } else {
        PanicPrintf("  RIP=0x"); PanicPutHex(FallbackRip);
        PanicPrintf("  RBP=0x"); PanicPutHex(GetRbp());
        PanicPutChar('\n');
    }

    /* ---- Backtrace ---- */
    PanicPutString("*** Call trace:\n");
    UINTPTR Frames[MAX_FRAMES];
    PanicUnwindSafe(Frames, MAX_FRAMES, Rip,
                    Frame ? Frame->RBP : GetRbp());
    UINT32 Shown = 0;
    for (UINT32 I = 0; I < MAX_FRAMES && !GBsodFull; I++) {
        if (Frames[I] == 0) break;
        PanicPrintf("  [%02u] 0x", Shown);
        PanicPutHex(Frames[I]);
        if (Frames[I] >= KBase) PanicPrintf("  (kernel+0x");
        if (Frames[I] >= KBase) PanicPutHex(Frames[I] - KBase);
        if (Frames[I] >= KBase) PanicPutChar(')');
        PanicPutChar('\n');
        Shown++;
    }
    PanicFg = White;

    PanicPutChar('\n');
    PanicPutString("SYSTEM HALTED\n");
}

/* ============================================================================
 * Public API
 * ========================================================================== */
VOID FatalWithFrame(CONST CHAR *Message, InterruptFrame *Frame,
                    CONST CHAR *File, INT Line, CONST CHAR *Func) {
    UINT32 Old = __sync_lock_test_and_set(&GPanicActive, 1);
    if (Old) PanicHaltForever();
    GPanicActive = 1;
    StopOtherCpus();
    PanicShow(Message, File, Line, Func, Frame, 0);
    PanicHaltForever();
}

VOID FatalImpl(CONST CHAR *Message, CONST CHAR *File, INT Line,
               CONST CHAR *Func, UINTPTR CallerRip) {
    UINT32 Old = __sync_lock_test_and_set(&GPanicActive, 1);
    if (Old) PanicHaltForever();
    GPanicActive = 1;
    StopOtherCpus();
    PanicShow(Message, File, Line, Func, NULLPTR, CallerRip);
    PanicHaltForever();
}