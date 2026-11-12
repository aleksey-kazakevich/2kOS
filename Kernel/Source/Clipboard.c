#include <Mem/Allocator.h>
#include <Lib/String.h>
#include <Clipboard.h>
#include <SpinLock.h>

STATIC CHAR    *GClipBuf = NULLPTR;
STATIC UINT32   GClipLen = 0;
STATIC SpinLock GClipLock;

VOID ClipboardInit(VOID) {
    SpinLockInit(&GClipLock);
    GClipBuf = NULLPTR;
    GClipLen = 0;
}

VOID ClipboardSet(const CHAR *Text, UINT32 Len) {
    if (!Text) return;
    if (Len > CLIPBOARD_MAX_SIZE) Len = CLIPBOARD_MAX_SIZE;

    CHAR *Copy = (CHAR *)MemoryAllocate(Len + 1);
    if (!Copy) return;
    MemCpy(Copy, Text, Len);
    Copy[Len] = '\0';

    UINTPTR F = SpinLockAcquireIrq(&GClipLock);
    if (GClipBuf) MemoryFree(GClipBuf);
    GClipBuf = Copy;
    GClipLen = Len;
    SpinLockReleaseIrq(&GClipLock, F);
}

UINT32 ClipboardGet(CHAR *Out, UINT32 MaxLen) {
    if (!Out || MaxLen == 0) return 0;

    UINTPTR F = SpinLockAcquireIrq(&GClipLock);
    UINT32 N = (GClipLen < MaxLen - 1) ? GClipLen : (MaxLen - 1);
    if (GClipBuf && N > 0) MemCpy(Out, GClipBuf, N);
    Out[N] = '\0';
    SpinLockReleaseIrq(&GClipLock, F);
    return N;
}

BOOL ClipboardIsEmpty(VOID) {
    UINTPTR F = SpinLockAcquireIrq(&GClipLock);
    BOOL R = (GClipLen == 0);
    SpinLockReleaseIrq(&GClipLock, F);
    return R;
}

VOID ClipboardClear(VOID) {
    UINTPTR F = SpinLockAcquireIrq(&GClipLock);
    if (GClipBuf) { MemoryFree(GClipBuf); GClipBuf = NULLPTR; }
    GClipLen = 0;
    SpinLockReleaseIrq(&GClipLock, F);
}
