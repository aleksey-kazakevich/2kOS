#pragma once

#include <Mem/PhysAlloc.h>
#include <KObj/KObj.h>
#include <SpinLock.h>
#include <Types.h>

#define SHM_MAX_PAGES  256   /* 1 MB max per object */

typedef struct ShmBacking {
    UINT64  PagePhys[SHM_MAX_PAGES];
    UINT32  PageCount;
    UINT32  Size;
    VOLATILE UINT32 RefCount;
    SpinLock Lock;
} ShmBacking;

INT  ShmBackingCreate(UINT32 InitialSize, ShmBacking **Out);
VOID ShmBackingAcquire(ShmBacking *B);
VOID ShmBackingRelease(ShmBacking *B);
INT  ShmBackingResize(ShmBacking *B, UINT32 NewSize);

UINT64 ShmBackingGetPage(ShmBacking *B, UINT32 PageIndex);
UINT32 ShmBackingGetSize(ShmBacking *B);

KObj *KObjCreateShm(KObj *Parent, CONST CHAR *Name, UINT32 InitialSize);
KObj *EnsureShmDir(VOID);