#include <Drivers/Framebuffer.h>
#include <Mem/Allocator.h>
#include <Io/StdWarn.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <Return.h>
#include <Gdl.h>

EXTERN(SpinLock, GGdlLock);
EXTERN(GdlDevice, *GPrimaryDevice);
EXTERN(ListHead, GGdlDevices);

/* ============================================================================
 * Internal: attach the primary device and force a full repaint.
 *
 * Caller must NOT hold GGdlLock — we take it only for the assignment,
 * then drop it and let GdlPresent run its own locking.
 * ========================================================================== */

STATIC VOID GdlMakePrimary(GdlDevice *Dev) {
    if (!Dev) return;

    /* Force full redraw on the new primary so that the very first
     * Present paints the whole screen. The previous primary is
     * untouched, so switching back is cheap. */
    for (UINT32 I = 0; I < Dev->LayerCount; I++) {
        if (Dev->Layers[I].Device) {
            Dev->Layers[I].DirtyFull  = TRUE;
            Dev->Layers[I].DirtyCount = 0;
        }
    }
    Dev->AnyDirty = TRUE;
}

/* ============================================================================
 * GdlInitGpus
 *
 * Driver probe order matters only for diagnostics; priority is what
 * actually decides the primary. We call VMSVGA first because on real
 * VMware/QEMU it wins, and on plain hardware it simply returns
 * NOT_FOUND without touching the framebuffer.
 * ========================================================================== */

INT GdlInitGpus(VOID) {
    if (!GdlIsInitialized()) return NO_OBJECT;

    /* --- 2. Software fallback. Always registered — it costs one page
     * of heap and gives us a guaranteed-working device for commands
     * like `gpu list` even on a pure VM. --- */
    INT Soft = GdlAttachSoftwareFramebuffer();
    if (Soft != SUCCESS && Soft != ALREADY_EXISTS) {
        StdErrPrintf("gpu: software framebuffer failed (%d)\n", Soft);
        return Soft;
    }

    /* --- 3. Pick the highest-priority device as primary. --- */
    INT Rc = GdlSwitchGpu(NULLPTR);
    if (Rc != SUCCESS) {
        StdErrPrintf("gpu: no usable primary device\n");
        return Rc;
    }

    StdOutPrintf("gpu: primary is '%s'\n",
                 GdlGetPrimaryDevice() ? GdlGetPrimaryDevice()->Name : "?");
    return SUCCESS;
}

/* ============================================================================
 * GdlSwitchGpu
 * ========================================================================== */

INT GdlSwitchGpu(const CHAR *Name) {
    if (!GdlGetWidth()) return NO_OBJECT;

    GdlDevice *Target = NULLPTR;

    if (Name && Name[0]) {
        Target = GdlFindDevice(Name);
        if (!Target) {
            StdErrPrintf("gpu: no device named '%s'\n", Name);
            return NOT_FOUND;
        }
        if (!Target->Layers[0].Device) {
            StdErrPrintf("gpu: '%s' has no root layer\n", Name);
            return DEVICE_INVALID;
        }
    } else {
        /* Pick highest-priority usable device. We do this via a quick
         * linear scan; GdlGetPrimaryDevice() returns whatever was set
         * last, which may be stale after a failed probe. */
        GdlGpuInfo Info[GDL_MAX_DEVICES];
        UINT32 N = GdlGpuEnumerate(Info, GDL_MAX_DEVICES);
        if (N == 0) return NOT_FOUND;

        /* GdlGpuEnumerate sorts by priority descending. */
        Target = GdlFindDevice(Info[0].Name);
        if (!Target) return NOT_FOUND;
    }

    /* Already primary → nothing to do, just force a repaint so that
     * the caller sees a deterministic "screen is fresh" state. */
    if (Target == GdlGetPrimaryDevice()) {
        GdlMarkFullDirty(GdlLayerOf(0));
        GdlPresent(TRUE);
        return SUCCESS;
    }

    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);
    GdlDevice *Old = GPrimaryDevice;
    GPrimaryDevice = Target;
    GdlMakePrimary(Target);
    SpinLockReleaseIrq(&GGdlLock, F);

    StdOutPrintf("gpu: primary '%s' -> '%s'\n",
                 Old ? Old->Name : "(none)", Target->Name);

    /* Present on the new device. The old one keeps its layers and
     * buffers alive — switching back is another call to this
     * function, not a re-init. */
    GdlPresent(TRUE);

    return SUCCESS;
}

/* ============================================================================
 * Enumeration
 * ========================================================================== */

UINT32 GdlGpuEnumerate(GdlGpuInfo *Out, UINT32 Max) {
    if (!Out || Max == 0) return 0;

    UINT32 Count = 0;
    GdlDevice *Primary = GdlGetPrimaryDevice();

    UINTPTR F = SpinLockAcquireIrq(&GGdlLock);

    /* Simple insertion sort by descending priority. We copy the data
     * out into the caller's buffer, so subsequent GdlRegisterDevice
     * calls cannot invalidate pointers. */
    ListHead *Pos;
    ListForEach(Pos, &GGdlDevices) {
        GdlDevice *D = ListEntry(Pos, GdlDevice, Node);

        /* Skip devices without a root layer — they can't be selected. */
        if (!D->Layers[0].Device) continue;

        if (Count >= Max) {
            /* Full: replace the lowest-priority entry if D beats it. */
            UINT32 Worst = 0;
            for (UINT32 I = 1; I < Count; I++) {
                if (Out[I].Priority < Out[Worst].Priority) Worst = I;
            }
            if (D->Priority <= Out[Worst].Priority) continue;
            Count = Worst;
        }

        GdlGpuInfo *E = &Out[Count];
        StrnCpy(E->Name, D->Name, GDL_NAME_MAX - 1);
        E->Priority  = D->Priority;
        E->IsPrimary = (D == Primary);
        Count++;

        /* Bubble up to preserve descending order. */
        for (UINT32 I = Count - 1; I > 0; I--) {
            if (Out[I-1].Priority < Out[I].Priority) {
                GdlGpuInfo T = Out[I-1];
                Out[I-1] = Out[I];
                Out[I]   = T;
            } else break;
        }
    }

    SpinLockReleaseIrq(&GGdlLock, F);
    return Count;
}