#include <Mem/Allocator.h>
#include <Mem/PhysAlloc.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <KObj/KObj.h>
#include <KObj/Shm.h>
#include <Return.h>

/* ============================================================================
* ShmBacking lifecycle
* ========================================================================== */
INT ShmBackingCreate(UINT32 InitialSize, ShmBacking **Out) {
    if (!Out) RETURN(INCORRECT_VALUE);
    if (InitialSize == 0) InitialSize = PAGE_SIZE;
    InitialSize = (InitialSize + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    UINT32 Pages = InitialSize / PAGE_SIZE;
    if (Pages > SHM_MAX_PAGES) RETURN(INCORRECT_VALUE);

    ShmBacking *B = (ShmBacking *)MemoryAllocate(sizeof(ShmBacking));
    if (!B) RETURN(NO_MEMORY);
    MemSet(B, 0, sizeof(*B));
    SpinLockInit(&B->Lock);

    for (UINT32 I = 0; I < Pages; I++) {
        VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
        if (!Phys) {
            /* Rollback */
            for (UINT32 J = 0; J < I; J++)
                PhysAllocFreePage(PhysAllocGet(), (VOID *)B->PagePhys[J]);
            MemoryFree(B);
            RETURN(NO_MEMORY);
        }
        B->PagePhys[I] = (UINT64)Phys;
        MemSet((VOID *)PhysToVirt((UINT64)Phys), 0, PAGE_SIZE);
    }
    B->PageCount = Pages;
    B->Size      = InitialSize;
    B->RefCount  = 1;
    *Out = B;
    RETURN(SUCCESS);
}

VOID ShmBackingAcquire(ShmBacking *B) {
    if (!B) return;
    __sync_fetch_and_add(&B->RefCount, 1);
}

VOID ShmBackingRelease(ShmBacking *B) {
    if (!B) return;
    UINT32 Old = __sync_fetch_and_sub(&B->RefCount, 1);
    if (Old != 1) return;
    /* Last owner — free pages */
    for (UINT32 I = 0; I < B->PageCount; I++) {
        if (B->PagePhys[I])
            PhysAllocFreePage(PhysAllocGet(), (VOID *)B->PagePhys[I]);
    }
    MemoryFree(B);
}

INT ShmBackingResize(ShmBacking *B, UINT32 NewSize) {
    if (!B) RETURN(NO_OBJECT);
    NewSize = (NewSize + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (NewSize == 0) NewSize = PAGE_SIZE;
    UINT32 NewPages = NewSize / PAGE_SIZE;
    if (NewPages > SHM_MAX_PAGES) RETURN(INCORRECT_VALUE);

    UINTPTR F = SpinLockAcquireIrq(&B->Lock);
    if (NewPages > B->PageCount) {
        /* Grow: allocate new pages */
        for (UINT32 I = B->PageCount; I < NewPages; I++) {
            VOID *Phys = PhysAllocAllocatePage(PhysAllocGet());
            if (!Phys) {
                SpinLockReleaseIrq(&B->Lock, F);
                RETURN(NO_MEMORY);
            }
            B->PagePhys[I] = (UINT64)Phys;
            MemSet((VOID *)PhysToVirt((UINT64)Phys), 0, PAGE_SIZE);
        }
    } else if (NewPages < B->PageCount) {
        /* Shrink: free tail pages */
        for (UINT32 I = NewPages; I < B->PageCount; I++) {
            if (B->PagePhys[I])
                PhysAllocFreePage(PhysAllocGet(), (VOID *)B->PagePhys[I]);
            B->PagePhys[I] = 0;
        }
    }
    B->PageCount = NewPages;
    B->Size      = NewSize;
    SpinLockReleaseIrq(&B->Lock, F);
    RETURN(SUCCESS);
}

UINT64 ShmBackingGetPage(ShmBacking *B, UINT32 PageIndex) {
    if (!B || PageIndex >= B->PageCount) return 0;
    return B->PagePhys[PageIndex];
}

UINT32 ShmBackingGetSize(ShmBacking *B) {
    return B ? B->Size : 0;
}

/* ============================================================================
* KObj integration
* ========================================================================== */
STATIC VOID ShmKObjDestroy(KObj *Obj) {
    if (!Obj || !Obj->Private) return;
    ShmBacking *B = (ShmBacking *)Obj->Private;
    ShmBackingRelease(B);
    Obj->Private = NULLPTR;
}

STATIC KObjOperations GShmOps = {
    .Read    = NULLPTR,
    .Write   = NULLPTR,
    .Ioctl   = NULLPTR,
    .Close   = NULLPTR,
    .Destroy = ShmKObjDestroy,
};

KObj *KObjCreateShm(KObj *Parent, CONST CHAR *Name, UINT32 InitialSize) {
    if (!Parent || !Name || !Name[0]) return NULLPTR;
    if (Parent->Type != KOBJ_TYPE_DIRECTORY) return NULLPTR;

    ShmBacking *B = NULLPTR;
    if (ShmBackingCreate(InitialSize, &B) != SUCCESS) return NULLPTR;

    KObj *Obj = KObjCreate(Parent, Name, KOBJ_TYPE_SHM, &GShmOps, B);
    if (!Obj) {
        ShmBackingRelease(B);
        return NULLPTR;
    }
    Obj->Access = KOBJ_ACCESS_BOTH;
    return Obj;
}

KObj *EnsureShmDir(VOID) {
    KObj *DevDir = KObjFindByPath("\\Device");
    if (!DevDir) {
        DevDir = KObjCreate(KObjGetRoot(), "Device",
                            KOBJ_TYPE_DIRECTORY, NULLPTR, NULLPTR);
        if (!DevDir) return NULLPTR;
    }
    KObj *ShmDir = KObjFindByPathRelative(DevDir, "Shm");
    if (!ShmDir) {
        ShmDir = KObjCreate(DevDir, "Shm",
                            KOBJ_TYPE_DIRECTORY, NULLPTR, NULLPTR);
    }
    KObjUnref(DevDir);
    return ShmDir;
}