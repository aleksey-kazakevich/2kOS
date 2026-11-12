#include <Asm/Hypervisor.h>
#include <Lib/String.h>

STATIC HypervisorInfo GHyper = {0};
STATIC BOOL GHyperDetected = FALSE;

VOID HypervisorDetect(VOID) {
    if (GHyperDetected) return;
    GHyperDetected = TRUE;

    UINT32 Eax, Ebx, Ecx, Edx;
    Cpuid(1, &Eax, &Ebx, &Ecx, &Edx);
    if (!(Ecx & (1u << 31))) {
        GHyper.Present = FALSE;
        GHyper.Kind    = HYPERVISOR_NONE;
        GHyper.Vendor[0] = '\0';
        return;
    }

    GHyper.Present = TRUE;

    /* Read the hypervisor vendor string from CPUID.0x40000000. */
    CpuidLeaf(0x40000000, 0, &Eax, &Ebx, &Ecx, &Edx);
    GHyper.MaxLeaf = Eax;

    UINT32 Parts[3] = { Ebx, Ecx, Edx };
    INT Pos = 0;
    for (INT P = 0; P < 3; P++) {
        for (INT I = 0; I < 4; I++) {
            GHyper.Vendor[Pos++] = (CHAR)((Parts[P] >> (I * 8)) & 0xFF);
        }
    }
    GHyper.Vendor[12] = '\0';

    /* Classify. */
    if (StrnCmp(GHyper.Vendor, "TCGTCGTCGTCG", 12) == 0 ||
        StrnCmp(GHyper.Vendor, "KVMKVMKVM", 9) == 0) {
        /* QEMU/KVM: "TCGTCGTCGTCG" for TCG, "KVMKVMKVM\0\0\0" for KVM. */
        GHyper.Kind = (StrnCmp(GHyper.Vendor, "KVMKVMKVM", 9) == 0)
                    ? HYPERVISOR_QEMU_KVM
                    : HYPERVISOR_QEMU_TCG;
    }
    else if (StrnCmp(GHyper.Vendor, "VMwareVMware", 12) == 0) {
        GHyper.Kind = HYPERVISOR_VMWARE;
    }
    else if (StrnCmp(GHyper.Vendor, "VBoxVBoxVBox", 12) == 0) {
        GHyper.Kind = HYPERVISOR_VIRTUALBOX;
    }
    else if (StrnCmp(GHyper.Vendor, "Microsoft Hv", 12) == 0) {
        GHyper.Kind = HYPERVISOR_HYPERV;
    }
    else if (StrnCmp(GHyper.Vendor, "XenVMMXenVMM", 12) == 0) {
        GHyper.Kind = HYPERVISOR_XEN;
    }
    else if (StrnCmp(GHyper.Vendor, "BochsBochsBo", 12) == 0) {
        GHyper.Kind = HYPERVISOR_BOCHS;
    }
    else if (StrnCmp(GHyper.Vendor, " lrpepyh  vr", 12) == 0 ||
             StrnCmp(GHyper.Vendor, "prl hyperv  ", 12) == 0) {
        /* Parallels: " lrpepyh  vr" (little endian "prl hyperv") */
        GHyper.Kind = HYPERVISOR_PARALLELS;
    }
    else {
        GHyper.Kind = HYPERVISOR_UNKNOWN;
    }
}

const HypervisorInfo *HypervisorGet(VOID) {
    if (!GHyperDetected) HypervisorDetect();
    return &GHyper;
}

HypervisorKind HypervisorGetKind(VOID) {
    return HypervisorGet()->Kind;
}

BOOL HypervisorIs(HypervisorKind K) {
    return HypervisorGetKind() == K;
}

const CHAR *HypervisorKindName(HypervisorKind K) {
    switch (K) {
    case HYPERVISOR_NONE:         return "none (bare metal)";
    case HYPERVISOR_QEMU_TCG:     return "QEMU (TCG)";
    case HYPERVISOR_QEMU_KVM:     return "QEMU/KVM";
    case HYPERVISOR_VMWARE:       return "VMware";
    case HYPERVISOR_VIRTUALBOX:   return "VirtualBox";
    case HYPERVISOR_HYPERV:       return "Hyper-V";
    case HYPERVISOR_XEN:          return "Xen";
    case HYPERVISOR_BOCHS:        return "Bochs";
    case HYPERVISOR_PARALLELS:    return "Parallels";
    default:                      return "unknown";
    }
}