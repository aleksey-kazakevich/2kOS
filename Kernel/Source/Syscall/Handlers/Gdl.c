#include <Syscall/Internal.h>
#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Gdl.h>

#define GDL_MAX_STRING_LEN   4096
#define GDL_MAX_BLIT_PIXELS  (2048 * 2048)   /* 16 MB cap */

/* ============================================================================
* SYS_2KOS_GDL — unified graphics syscall
*
* All drawing targets the root layer (layer 0) of the primary GDL device.
* Colors are 0xAARRGGBB.
* ========================================================================== */
UINT64 Sys2KosGdlHandler(UINT64 Cmd, UINT64 A1, UINT64 A2, UINT64 A3,
                         UINT64 A4, UINT64 A5) {
    Task *Cur = GetCurrentTask();
    if (!Cur || !Cur->IsUser) return SYSCALL_ERR(EPERM);

    GdlLayer *L = GdlLayerOf(0);
    if (!L) return SYSCALL_ERR(EIO);

    switch (Cmd) {

    /* ---- GET_INFO: write (width, height) to user buffer ---- */
    case GDL_CMD_GET_INFO: {
        if (!IsUserPointer((VOID *)A1)) return SYSCALL_ERR(EFAULT);
        UINT32 Info[2];
        Info[0] = GdlGetWidth();
        Info[1] = GdlGetHeight();
        if (SyscallCopyToUser((VOID *)A1, Info, sizeof(Info)) != 0)
            return SYSCALL_ERR(EFAULT);
        return 0;
    }

    /* ---- FILL_RECT ---- */
    case GDL_CMD_FILL_RECT:
        return (UINT64)GdlFillRect(L, (INT32)A1, (INT32)A2,
                                   (UINT32)A3, (UINT32)A4, (UINT32)A5);

    /* ---- DRAW_RECT (outline) ---- */
    case GDL_CMD_DRAW_RECT:
        return (UINT64)GdlDrawRect(L, (INT32)A1, (INT32)A2,
                                   (UINT32)A3, (UINT32)A4, (UINT32)A5);

    /* ---- DRAW_STRING: null-terminated user string ---- */
    case GDL_CMD_DRAW_STRING: {
        if (!IsUserPointer((VOID *)A5)) return SYSCALL_ERR(EFAULT);
        CHAR Buf[GDL_MAX_STRING_LEN];
        INT Rc = SyscallCopyStringFromUserBounded((CONST CHAR *)A5,
                                                  Buf, sizeof(Buf));
        if (Rc != 0) return SYSCALL_ERR(EFAULT);
        return (UINT64)GdlDrawString(L, Buf, (INT32)A1, (INT32)A2,
                                     (UINT32)A3, (UINT32)A4);
    }

    /* ---- PUT_PIXEL ---- */
    case GDL_CMD_PUT_PIXEL:
        return (UINT64)GdlPutPixel(L, (INT32)A1, (INT32)A2, (UINT32)A3);

    /* ---- CLEAR ---- */
    case GDL_CMD_CLEAR:
        return (UINT64)GdlClearLayer(L, (UINT32)A1);

    /* ---- PRESENT ---- */
    case GDL_CMD_PRESENT:
        return (UINT64)GdlPresent(A1 ? TRUE : FALSE);

    /* ---- DRAW_LINE ---- */
    case GDL_CMD_DRAW_LINE:
        return (UINT64)GdlDrawLine(L, (INT32)A1, (INT32)A2,
                                   (INT32)A3, (INT32)A4, (UINT32)A5);

    /* ---- FILL_CIRCLE ---- */
    case GDL_CMD_FILL_CIRCLE:
        return (UINT64)GdlFillCircle(L, (INT32)A1, (INT32)A2,
                                     (UINT32)A3, (UINT32)A4);

    /* ---- DRAW_CIRCLE (outline) ---- */
    case GDL_CMD_DRAW_CIRCLE:
        return (UINT64)GdlDrawCircle(L, (INT32)A1, (INT32)A2,
                                     (UINT32)A3, (UINT32)A4);

    /* ---- BLIT: copy user bitmap to root layer ---- */
    case GDL_CMD_BLIT: {
        if (!IsUserPointer((VOID *)A5)) return SYSCALL_ERR(EFAULT);
        UINT32 W = (UINT32)A3;
        UINT32 H = (UINT32)A4;
        if (W == 0 || H == 0) return SYSCALL_ERR(EINVAL);
        if ((UINT64)W * (UINT64)H > GDL_MAX_BLIT_PIXELS)
            return SYSCALL_ERR(EINVAL);
        USIZE Bytes = (USIZE)W * H * 4;
        UINT32 *Buf = (UINT32 *)MemoryAllocate(Bytes);
        if (!Buf) return SYSCALL_ERR(ENOMEM);
        if (SyscallCopyFromUser(Buf, (CONST VOID *)A5, Bytes) != 0) {
            MemoryFree(Buf);
            return SYSCALL_ERR(EFAULT);
        }
        INT Rc = GdlBlit(L, (INT32)A1, (INT32)A2, W, H, Buf);
        MemoryFree(Buf);
        return (UINT64)Rc;
    }

    default:
        return SYSCALL_ERR(EINVAL);
    }
}