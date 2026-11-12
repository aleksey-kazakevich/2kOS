#pragma once

#include <Asm/Cpu.h>
#include <Types.h>

typedef enum {
    HYPERVISOR_NONE = 0,
    HYPERVISOR_QEMU_TCG,
    HYPERVISOR_QEMU_KVM,
    HYPERVISOR_VMWARE,
    HYPERVISOR_VIRTUALBOX,
    HYPERVISOR_HYPERV,
    HYPERVISOR_XEN,
    HYPERVISOR_BOCHS,
    HYPERVISOR_PARALLELS,
    HYPERVISOR_UNKNOWN,
} HypervisorKind;

typedef struct {
    BOOL         Present;              /* CPUID.1:ECX[31] */
    HypervisorKind Kind;
    CHAR         Vendor[13];           /* 12 bytes + NUL, e.g. "VBoxVBoxVBox" */
    UINT32       MaxLeaf;              /* CPUID.0x40000000.EAX */
} HypervisorInfo;

/* Detects the hypervisor once at boot. Safe to call multiple times. */
VOID HypervisorDetect(VOID);

const HypervisorInfo *HypervisorGet(VOID);
HypervisorKind HypervisorGetKind(VOID);
const CHAR *HypervisorKindName(HypervisorKind K);
BOOL HypervisorIs(HypervisorKind K);