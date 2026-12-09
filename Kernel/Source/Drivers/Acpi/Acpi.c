#include <Drivers/Acpi/Acpi.h>
#include <Drivers/Acpi/Aml.h>
#include <Drivers/Chipset.h>
#include <Mem/Allocator.h>
#include <Io/StdWarn.h>
#include <Mem/Paging.h>
#include <Lib/String.h>
#include <Io/StdOut.h>
#include <Io/StdErr.h>
#include <SysDevice.h>
#include <Lib/StdIo.h>
#include <Asm/Cpu.h>
#include <KDriver.h>
#include <Asm/Io.h>
#include <Return.h>

/* ============================================================================
 * Global state
 * ========================================================================== */

STATIC Acpi GAcpi = {0};
STATIC SysDevice *GAcpiDevice = NULLPTR;

/* ============================================================================
 * Helpers
 * ========================================================================== */

UINT8 AcpiChecksum(VOID *Table, UINT32 Length) {
    UINT8 Sum = 0;
    UINT8 *Bytes = (UINT8 *)Table;
    for (UINT32 I = 0; I < Length; I++) {
        Sum += Bytes[I];
    }
    return Sum;
}

STATIC BOOL AcpiValidateRsdp(RSDPV2 *Rsdp) {
    if (MemCmp(Rsdp->V1.Signature, ACPI_RSDP_SIGNATURE, 8) != 0) {
        return FALSE;
    }

    UINT8 V1Checksum = AcpiChecksum(Rsdp, ACPI_RSDP_V1_SIZE);
    if (V1Checksum != 0) {
        return FALSE;
    }

    if (Rsdp->V1.Revision >= 2) {
        if (Rsdp->Length > sizeof(RSDPV2)) {
            return FALSE;
        }
        UINT8 V2Checksum = AcpiChecksum(Rsdp, Rsdp->Length);
        if (V2Checksum != 0) {
            return FALSE;
        }
        GAcpi.UseXsdt = TRUE;
    }

    return TRUE;
}

/* ============================================================================
 * Table registry
 * ========================================================================== */

STATIC VOID AcpiRegistryAdd(SDTHeader *Table) {
    if (!Table) return;

    /* Duplicate check by physical address, not by signature: two
     * different SSDTs have the same signature "SSDT" and both matter. */
    UINT64 Phys = VirtToPhys((UINT64)(UINTPTR)Table);
    for (UINT32 I = 0; I < GAcpi.Registry.Count; I++) {
        SDTHeader *Existing = GAcpi.Registry.Tables[I];
        if (Existing == Table) return;
        if (VirtToPhys((UINT64)(UINTPTR)Existing) == Phys) return;
    }

    if (GAcpi.Registry.Count >= ACPI_TABLE_MAX) {
        StdWarnPrintf("acpi: registry full (%u tables), table %.4s dropped\n",
                      GAcpi.Registry.Count, Table->Signature);
        return;
    }
    GAcpi.Registry.Tables[GAcpi.Registry.Count++] = Table;
}

STATIC SDTHeader *AcpiRegistryFind(CONST CHAR *Signature) {
    if (!Signature) return NULLPTR;
    for (UINT32 I = 0; I < GAcpi.Registry.Count; I++) {
        SDTHeader *T = GAcpi.Registry.Tables[I];
        if (MemCmp(T->Signature, Signature, 4) == 0) return T;
    }
    return NULLPTR;
}

STATIC SDTHeader *AcpiRegistryFindIndexed(CONST CHAR *Signature, INT Index) {
    if (!Signature) return NULLPTR;
    INT Seen = 0;
    for (UINT32 I = 0; I < GAcpi.Registry.Count; I++) {
        SDTHeader *T = GAcpi.Registry.Tables[I];
        if (MemCmp(T->Signature, Signature, 4) != 0) continue;
        if (Seen == Index) return T;
        Seen++;
    }
    return NULLPTR;
}

/*
 * Walk XSDT/RSDT once and copy every valid table into the registry.
 * The Linux kernel does the same in acpi_tb_parse_root_table().
 */
STATIC VOID AcpiEnumerateAllTables(VOID) {
    GAcpi.Registry.Count = 0;

    if (GAcpi.UseXsdt && GAcpi.Xsdt) {
        UINT32 Count = (GAcpi.Xsdt->Header.Length - sizeof(SDTHeader)) / 8;
        UINT64 *Entries = (UINT64 *)((UINTPTR)GAcpi.Xsdt + sizeof(SDTHeader));
        for (UINT32 I = 0; I < Count; I++) {
            SDTHeader *H = (SDTHeader *)(UINTPTR)PhysToVirt(Entries[I]);
            if (!H) continue;
            if (MemCmp(H->Signature, "DSDT", 4) == 0) {
                /* DSDT is stored separately; keep it too. */
            }
            if (AcpiChecksum(H, H->Length) != 0) {
                StdWarnPrintf("acpi: bad checksum on %.4s @0x%llX\n",
                              H->Signature, Entries[I]);
                continue;
            }
            AcpiRegistryAdd(H);
        }
    } else if (GAcpi.Rsdt) {
        UINT32 Count = (GAcpi.Rsdt->Header.Length - sizeof(SDTHeader)) / 4;
        UINT32 *Entries = (UINT32 *)((UINTPTR)GAcpi.Rsdt + sizeof(SDTHeader));
        for (UINT32 I = 0; I < Count; I++) {
            SDTHeader *H = (SDTHeader *)(UINTPTR)PhysToVirt(Entries[I]);
            if (!H) continue;
            if (AcpiChecksum(H, H->Length) != 0) {
                StdWarnPrintf("acpi: bad checksum on %.4s @0x%llX\n",
                              H->Signature, Entries[I]);
                continue;
            }
            AcpiRegistryAdd(H);
        }
    }
}

/* ============================================================================
 * Find (registry first, then raw walk)
 * ========================================================================== */

STATIC SDTHeader *AcpiFindTableInternal(CONST CHAR *Signature, INT Index) {
    if (!GAcpi.Rsdt && !GAcpi.Xsdt) return NULLPTR;
    if (!Signature) return NULLPTR;
    if (Index < 0) return NULLPTR;

    SDTHeader *RegistryHit = (Index == 0)
        ? AcpiRegistryFind(Signature)
        : AcpiRegistryFindIndexed(Signature, Index);
    if (RegistryHit) return RegistryHit;

    INT Found = 0;

    if (GAcpi.UseXsdt && GAcpi.Xsdt) {
        UINT32 Count = (GAcpi.Xsdt->Header.Length - sizeof(SDTHeader)) / 8;
        UINT64 *Entries = (UINT64 *)((UINTPTR)GAcpi.Xsdt + sizeof(SDTHeader));
        for (UINT32 I = 0; I < Count; I++) {
            SDTHeader *H = (SDTHeader *)(UINTPTR)PhysToVirt(Entries[I]);
            if (MemCmp(H->Signature, Signature, 4) == 0) {
                if (Found == Index) {
                    if (AcpiChecksum(H, H->Length) == 0) return H;
                }
                Found++;
            }
        }
    } else if (GAcpi.Rsdt) {
        UINT32 Count = (GAcpi.Rsdt->Header.Length - sizeof(SDTHeader)) / 4;
        UINT32 *Entries = (UINT32 *)((UINTPTR)GAcpi.Rsdt + sizeof(SDTHeader));
        for (UINT32 I = 0; I < Count; I++) {
            SDTHeader *H = (SDTHeader *)(UINTPTR)PhysToVirt(Entries[I]);
            if (MemCmp(H->Signature, Signature, 4) == 0) {
                if (Found == Index) {
                    if (AcpiChecksum(H, H->Length) == 0) return H;
                }
                Found++;
            }
        }
    }

    return NULLPTR;
}

SDTHeader *AcpiFindTable(CONST CHAR *Signature) {
    return AcpiFindTableInternal(Signature, 0);
}

SDTHeader *AcpiFindTableWithIndex(CONST CHAR *Signature, INT Index) {
    return AcpiFindTableInternal(Signature, Index);
}

UINT32 AcpiGetTableCount(VOID) {
    return GAcpi.Registry.Count;
}

SDTHeader *AcpiGetTable(UINT32 Index) {
    if (Index >= GAcpi.Registry.Count) return NULLPTR;
    return GAcpi.Registry.Tables[Index];
}

CONST CHAR *AcpiTableSignature(SDTHeader *Table) {
    STATIC CHAR Buf[5];
    if (!Table) {
        Buf[0] = '\0';
        return Buf;
    }
    Buf[0] = Table->Signature[0];
    Buf[1] = Table->Signature[1];
    Buf[2] = Table->Signature[2];
    Buf[3] = Table->Signature[3];
    Buf[4] = '\0';
    return Buf;
}

/* ============================================================================
 * MADT parser
 * ========================================================================== */

STATIC INT AcpiParseMadt(VOID) {
    if (!GAcpi.Madt) RETURN(NO_OBJECT);

    AcpiApicInfo *Apic = &GAcpi.Apic;
    MemSet(Apic, 0, sizeof(AcpiApicInfo));

    Apic->LocalApicAddress = GAcpi.Madt->LocalApicAddress;

    UINT8 *Entry = (UINT8 *)GAcpi.Madt + sizeof(MADT);
    UINT8 *End = (UINT8 *)GAcpi.Madt + GAcpi.Madt->Header.Length;

    while (Entry + sizeof(MADTEntryHeader) <= End) {
        MADTEntryHeader *Header = (MADTEntryHeader *)Entry;
        if (Header->Length == 0) break;

        switch (Header->Type) {
        case MADT_TYPE_LOCAL_APIC: {
            MADTLocalApic *Lapic = (MADTLocalApic *)Entry;
            if (Header->Length < sizeof(*Lapic)) break;
            if (Apic->ProcessorCount < 64) {
                Apic->Processors[Apic->ProcessorCount].AcpiProcessorUid =
                    Lapic->AcpiProcessorId;
                Apic->Processors[Apic->ProcessorCount].ApicId = Lapic->ApicId;
                Apic->Processors[Apic->ProcessorCount].Enabled =
                    (Lapic->Flags & 1) != 0;
                Apic->Processors[Apic->ProcessorCount].X2Apic = FALSE;
                Apic->ProcessorCount++;
            }
            break;
        }

        case MADT_TYPE_PROCESSOR_LOCAL_X2APIC: {
            MADTLocalX2Apic *X2 = (MADTLocalX2Apic *)Entry;
            if (Header->Length < sizeof(*X2)) break;
            if (Apic->ProcessorCount < 64) {
                Apic->Processors[Apic->ProcessorCount].AcpiProcessorUid =
                    X2->AcpiProcessorUid;
                Apic->Processors[Apic->ProcessorCount].ApicId =
                    X2->LocalX2ApicId;
                Apic->Processors[Apic->ProcessorCount].Enabled =
                    (X2->Flags & 1) != 0;
                Apic->Processors[Apic->ProcessorCount].X2Apic = TRUE;
                Apic->UsesX2Apic = TRUE;
                Apic->ProcessorCount++;
            }
            break;
        }

        case MADT_TYPE_IO_APIC: {
            MADTIoApic *Io = (MADTIoApic *)Entry;
            if (Header->Length < sizeof(*Io)) break;
            if (Apic->IoApicCount < 16) {
                Apic->IoApics[Apic->IoApicCount].Address = Io->IoApicAddress;
                Apic->IoApics[Apic->IoApicCount].GsiBase =
                    Io->GlobalSystemInterruptBase;
                Apic->IoApics[Apic->IoApicCount].Id = Io->IoApicId;
                Apic->IoApics[Apic->IoApicCount].Version = 0;
                Apic->IoApics[Apic->IoApicCount].MaxRedir = 0;
                Apic->IoApicCount++;
            }
            break;
        }

        case MADT_TYPE_INT_SOURCE_OVERRIDE: {
            MADTIntSourceOverride *Ov = (MADTIntSourceOverride *)Entry;
            if (Header->Length < sizeof(*Ov)) break;
            if (Apic->IntOverrideCount < 16) {
                Apic->IntOverrides[Apic->IntOverrideCount].Bus = Ov->Bus;
                Apic->IntOverrides[Apic->IntOverrideCount].Source = Ov->Source;
                Apic->IntOverrides[Apic->IntOverrideCount].Gsi =
                    Ov->GlobalSystemInterrupt;
                Apic->IntOverrides[Apic->IntOverrideCount].Flags = Ov->Flags;
                Apic->IntOverrideCount++;
            }
            break;
        }

        default:
            break;
        }

        Entry += Header->Length;
    }

    RETURN(SUCCESS);
}

/* ============================================================================
 * DMAR parser (Intel VT-d)
 * ========================================================================== */

STATIC VOID AcpiDmarParseScopes(CONST UINT8 *Start, CONST UINT8 *End,
                                 UINT32 *OutCount,
                                 AcpiIommuScope *Scopes,
                                 UINT32 MaxScopes) {
    *OutCount = 0;
    CONST UINT8 *P = Start;
    while (P + 2 <= End) {
        UINT8 Type = P[0];
        UINT8 Len = P[1];
        if (Len < 8) break;
        if (P + Len > End) break;

        if (*OutCount < MaxScopes) {
            DmarDeviceScope *S = (DmarDeviceScope *)P;
            Scopes[*OutCount].Type = S->Type;
            Scopes[*OutCount].StartBus = S->StartBusNumber;
            Scopes[*OutCount].Path[0] = S->Path[0];
            Scopes[*OutCount].Path[1] = S->Path[1];
            (*OutCount)++;
        }
        (VOID)Type;
        P += Len;
    }
}

STATIC INT AcpiParseDmar(VOID) {
    SDTHeader *Raw = AcpiFindTable(ACPI_SIG_DMAR);
    if (!Raw) RETURN(NOT_FOUND);
    if (Raw->Length < sizeof(DMAR)) RETURN(INCORRECT_VALUE);

    DMAR *D = (DMAR *)Raw;

    AcpiIommuInfo *Io = &GAcpi.Iommu;
    MemSet(Io, 0, sizeof(*Io));
    Io->Kind = ACPI_IOMMU_INTEL_VTD;
    Io->Present = TRUE;
    Io->InterruptRemapping = (D->Flags & DMAR_FLAG_INTR_REMAP) != 0;
    Io->X2ApicOptOut = (D->Flags & DMAR_FLAG_X2APIC_OPT_OUT) != 0;

    CONST UINT8 *P = (CONST UINT8 *)D + sizeof(DMAR);
    CONST UINT8 *End = (CONST UINT8 *)D + D->Header.Length;

    while (P + sizeof(DmarEntryHeader) <= End) {
        DmarEntryHeader *H = (DmarEntryHeader *)P;
        if (H->Length < sizeof(DmarEntryHeader)) break;
        if (P + H->Length > End) break;

        if (H->Type == DMAR_TYPE_DRHD && H->Length >= sizeof(DmarDrhd)) {
            if (Io->UnitCount < ACPI_IOMMU_MAX_UNITS) {
                DmarDrhd *Drhd = (DmarDrhd *)H;
                AcpiIommuUnit *U = &Io->Units[Io->UnitCount];
                MemSet(U, 0, sizeof(*U));
                U->Kind = ACPI_IOMMU_INTEL_VTD;
                U->Segment = Drhd->Segment;
                U->MmioPhys = Drhd->RegisterBase;
                U->MmioSize = 0x1000;   /* VT-d registers fit in 4 KB */
                U->Flags = Drhd->Flags;
                U->HostAddressWidth = D->HostAddressWidth;

                /* Device scopes — only present when INCLUDE_PCI_ALL is clear.
                 * QEMU/VT-d with INCLUDE_PCI_ALL is implicit "everything". */
                if (!(Drhd->Flags & DMAR_DRHD_FLAG_INCLUDE_PCI_ALL)) {
                    AcpiDmarParseScopes(P + sizeof(DmarDrhd),
                                        P + H->Length,
                                        &U->ScopeCount,
                                        U->Scopes,
                                        ACPI_IOMMU_MAX_SCOPES);
                } else {
                    U->CoversAll = TRUE;
                }
                Io->UnitCount++;
            }
        } else if (H->Type == DMAR_TYPE_RMRR && H->Length >= sizeof(DmarRmrr)) {
            if (Io->RmrrCount < ACPI_IOMMU_MAX_RMRR) {
                DmarRmrr *R = (DmarRmrr *)H;
                AcpiIommuRegion *Reg = &Io->Rmrrs[Io->RmrrCount];
                MemSet(Reg, 0, sizeof(*Reg));
                Reg->Segment = R->Segment;
                Reg->Base = R->BaseAddress;
                Reg->End = R->EndAddress;
                AcpiDmarParseScopes(P + sizeof(DmarRmrr),
                                    P + H->Length,
                                    &Reg->ScopeCount,
                                    Reg->Scopes,
                                    ACPI_IOMMU_MAX_SCOPES);
                Io->RmrrCount++;
            }
        } else if (H->Type == DMAR_TYPE_ATSR) {
            /* ATSR — we don't enable ATS, but parse nothing for now. */
        }

        P += H->Length;
    }

    StdOutPrintf("acpi: DMAR: %u IOMMU unit(s), %u RMRR, intr-remap=%u\n",
                  Io->UnitCount, Io->RmrrCount,
                  Io->InterruptRemapping ? 1 : 0);
    RETURN(SUCCESS);
}

/* ============================================================================
 * IVRS parser (AMD-Vi)
 * ========================================================================== */

STATIC INT AcpiParseIvrs(VOID) {
    SDTHeader *Raw = AcpiFindTable(ACPI_SIG_IVRS);
    if (!Raw) RETURN(NOT_FOUND);
    if (Raw->Length < sizeof(IVRS)) RETURN(INCORRECT_VALUE);

    IVRS *I = (IVRS *)Raw;

    AcpiIommuInfo *Io = &GAcpi.Iommu;
    MemSet(Io, 0, sizeof(*Io));
    Io->Kind = ACPI_IOMMU_AMD_VI;
    Io->Present = TRUE;

    CONST UINT8 *P = (CONST UINT8 *)I + sizeof(IVRS);
    CONST UINT8 *End = (CONST UINT8 *)I + I->Header.Length;

    while (P + 4 <= End) {
        UINT8 Type = P[0];
        UINT16 Len = *(UINT16 *)(P + 2);
        if (Len < 4) break;
        if (P + Len > End) break;

        if (Type == IVRS_TYPE_IVHD_10 || Type == IVRS_TYPE_IVHD_11) {
            if (Len >= sizeof(IvhdLegacy) && Io->UnitCount < ACPI_IOMMU_MAX_UNITS) {
                IvhdLegacy *H = (IvhdLegacy *)P;
                AcpiIommuUnit *U = &Io->Units[Io->UnitCount];
                MemSet(U, 0, sizeof(*U));
                U->Kind = ACPI_IOMMU_AMD_VI;
                U->Segment = H->PciSegmentGroup;
                U->MmioPhys = H->BaseAddress;
                U->MmioSize = 0x1000;
                U->Flags = H->Flags;
                U->DeviceId = H->DeviceId;
                U->Efr = (UINT64)H->IommuAttributes[0]
                       | ((UINT64)H->IommuAttributes[1] << 8)
                       | ((UINT64)H->IommuAttributes[2] << 16)
                       | ((UINT64)H->IommuAttributes[3] << 24);
                if (Type == IVRS_TYPE_IVHD_11) {
                    CONST UINT8 *Q = P + sizeof(IvhdLegacy);
                    if (Q + 8 <= P + Len) {
                        U->Efr = *(UINT64 *)Q;
                    }
                }
                U->CoversAll = (Type == IVRS_TYPE_IVHD_11);
                Io->UnitCount++;
            }
        } else if (Type >= IVRS_TYPE_IVHD_40 && Type <= IVRS_TYPE_IVHD_44) {
            if (Len >= sizeof(IvhdModern) && Io->UnitCount < ACPI_IOMMU_MAX_UNITS) {
                IvhdModern *H = (IvhdModern *)P;
                AcpiIommuUnit *U = &Io->Units[Io->UnitCount];
                MemSet(U, 0, sizeof(*U));
                U->Kind = ACPI_IOMMU_AMD_VI;
                U->Segment = H->PciSegmentGroup;
                U->MmioPhys = H->BaseAddress;
                U->MmioSize = 0x1000;
                U->Flags = H->Flags;
                U->DeviceId = H->DeviceId;
                U->Efr = H->EfrRegisterImage;
                U->Efr2 = H->EfrRegisterImage2;
                U->CoversAll = (Type == IVRS_TYPE_IVHD_40 ||
                                Type == IVRS_TYPE_IVHD_42 ||
                                Type == IVRS_TYPE_IVHD_44);
                Io->UnitCount++;
            }
        } else if (Type == IVRS_TYPE_IVMD_ALL ||
                   Type == IVRS_TYPE_IVMD_SPEC ||
                   Type == IVRS_TYPE_IVMD_RANGE ||
                   Type == IVRS_TYPE_IVMD_ALL_30 ||
                   Type == IVRS_TYPE_IVMD_SPEC_30 ||
                   Type == IVRS_TYPE_IVMD_RANGE_30 ||
                   Type == IVRS_TYPE_IVMD_RANGE_33) {
            if (Len >= sizeof(Ivmd) && Io->RmrrCount < ACPI_IOMMU_MAX_RMRR) {
                Ivmd *M = (Ivmd *)P;
                AcpiIommuRegion *R = &Io->Rmrrs[Io->RmrrCount];
                MemSet(R, 0, sizeof(*R));
                R->Segment = M->PciSegmentGroup;
                R->Base = M->BaseAddress;
                R->End = M->BaseAddress + M->MemoryLength - 1;
                R->DeviceId = M->DeviceId;
                Io->RmrrCount++;
            }
        }

        P += Len;
    }

    StdOutPrintf("acpi: IVRS: %u IOMMU unit(s), %u IVMD range(s)\n",
                  Io->UnitCount, Io->RmrrCount);
    RETURN(SUCCESS);
}

/* ============================================================================
 * Public API
 * ========================================================================== */

Acpi *AcpiGet(VOID) {
    return &GAcpi;
}

AcpiApicInfo *AcpiGetApicInfo(VOID) {
    return &GAcpi.Apic;
}

UINT32 AcpiGetLocalApicAddr(VOID) {
    return GAcpi.Apic.LocalApicAddress;
}

UINT32 AcpiGetProcessorCount(VOID) {
    return GAcpi.Apic.ProcessorCount;
}

CONST AcpiProcessor *AcpiGetProcessor(UINT32 Index) {
    if (Index >= GAcpi.Apic.ProcessorCount) return NULLPTR;
    return &GAcpi.Apic.Processors[Index];
}

UINT32 AcpiGetIoApicCount(VOID) {
    return GAcpi.Apic.IoApicCount;
}

CONST AcpiIoApic *AcpiGetIoApic(UINT32 Index) {
    if (Index >= GAcpi.Apic.IoApicCount) return NULLPTR;
    return &GAcpi.Apic.IoApics[Index];
}

UINT32 AcpiGetOverrideCount(VOID) {
    return GAcpi.Apic.IntOverrideCount;
}

CONST AcpiIntOverride *AcpiGetOverride(UINT32 Index) {
    if (Index >= GAcpi.Apic.IntOverrideCount) return NULLPTR;
    return &GAcpi.Apic.IntOverrides[Index];
}

INT AcpiGetOverrideForSource(UINT8 Source, AcpiIntOverride *Out) {
    if (!Out) RETURN(INCORRECT_VALUE);
    for (UINT32 I = 0; I < GAcpi.Apic.IntOverrideCount; I++) {
        if (GAcpi.Apic.IntOverrides[I].Source == Source) {
            *Out = GAcpi.Apic.IntOverrides[I];
            RETURN(SUCCESS);
        }
    }
    RETURN(NOT_FOUND);
}

CONST AcpiIommuInfo *AcpiGetIommu(VOID) {
    return &GAcpi.Iommu;
}

INT AcpiInit(UINT64 RsdpAddr) {
    if (!RsdpAddr) RETURN(NO_OBJECT);

    MemSet(&GAcpi, 0, sizeof(GAcpi));
    GAcpi.Rsdp = (RSDPV2 *)(UINTPTR)RsdpAddr;

    if (!AcpiValidateRsdp(GAcpi.Rsdp)) {
        RETURN(NO_OBJECT);
    }

    if (GAcpi.UseXsdt) {
        GAcpi.Xsdt = (XSDT *)(UINTPTR)PhysToVirt(GAcpi.Rsdp->XsdtAddress);
        if (AcpiChecksum(GAcpi.Xsdt, GAcpi.Xsdt->Header.Length) != 0) {
            RETURN(INCORRECT_VALUE);
        }
    } else {
        GAcpi.Rsdt = (RSDT *)(UINTPTR)PhysToVirt(GAcpi.Rsdp->V1.RsdtAddress);
        if (AcpiChecksum(GAcpi.Rsdt, GAcpi.Rsdt->Header.Length) != 0) {
            RETURN(INCORRECT_VALUE);
        }
    }

    /* 1. Enumerate every table in the root. */
    AcpiEnumerateAllTables();

    /* 2. Grab typed pointers for the tables we use directly. */
    GAcpi.Fadt = (FADT *)AcpiFindTable(ACPI_SIG_FADT);
    GAcpi.Madt = (MADT *)AcpiFindTable(ACPI_SIG_MADT);
    GAcpi.Hpet = (HPET *)AcpiFindTable(ACPI_SIG_HPET);
    GAcpi.Mcfg = (MCFG *)AcpiFindTable(ACPI_SIG_MCFG);

    /* 3. DSDT / SSDTs. The DSDT is not in the registry (it's not in
     *    XSDT); we take it from the FADT. SSDTs are already there. */
    if (GAcpi.Fadt) {
        if (GAcpi.UseXsdt && GAcpi.Fadt->XDsdt) {
            GAcpi.Dsdt = (SDTHeader *)(UINTPTR)PhysToVirt(GAcpi.Fadt->XDsdt);
        } else if (GAcpi.Fadt->Dsdt) {
            GAcpi.Dsdt = (SDTHeader *)(UINTPTR)PhysToVirt(GAcpi.Fadt->Dsdt);
        }
    }

    GAcpi.SsdtCount = 0;
    for (UINT32 I = 0; I < GAcpi.Registry.Count && GAcpi.SsdtCount < 16; I++) {
        SDTHeader *T = GAcpi.Registry.Tables[I];
        if (MemCmp(T->Signature, "SSDT", 4) == 0) {
            GAcpi.Ssdts[GAcpi.SsdtCount++] = T;
        }
    }

    /* 4. APIC bus frequency (FADT rev >= 3). */
    if (GAcpi.Fadt && GAcpi.Fadt->Header.Revision >= 3) {
        GAcpi.ApicBusFreq = GAcpi.Fadt->ApicBusFreq;
        if (GAcpi.ApicBusFreq < 100000000) {
            GAcpi.ApicBusFreq = 0;
        }
    } else {
        GAcpi.ApicBusFreq = 0;
    }

    /* 5. Parse MADT. */
    if (GAcpi.Madt) {
        AcpiParseMadt();
    }

    /* 6. Parse I/O virtualization. Try Intel first, then AMD.
     *    Only one can be present on a given machine. */
    {
        INT Rc = AcpiParseDmar();
        if (Rc != SUCCESS) {
            AcpiParseIvrs();
        }
    }

    /* 7. AML namespace. */
    AmlInit(GAcpi.Dsdt, GAcpi.Ssdts, GAcpi.SsdtCount);

    /* 8. Driver + SysDevice. */
    KDriverRegister(KDriverGenerateStruct("ACPI", 0, TRUE, &GAcpi, NULLPTR));
    AcpiRegisterSysDevices();

    StdOutPrintf("acpi: %u table(s) in registry\n", GAcpi.Registry.Count);

    RETURN(SUCCESS);
}

/* ============================================================================
 * Generic Address Structure helpers
 * ========================================================================== */

STATIC UINT64 AcpiReadGas(UINT8 *Gas, UINT8 *WidthOut) {
    if (!Gas || Gas[0] == 0) return 0;

    UINT8 SpaceId = Gas[0];
    UINT8 BitWidth = Gas[1];
    UINT64 Addr = *(UINT64 *)(Gas + 4);

    if (WidthOut) *WidthOut = BitWidth;

    if (SpaceId != 0 && SpaceId != 1) return 0;
    return Addr;
}

STATIC UINT8 AcpiGetGasWidth(UINT8 *Gas) {
    if (!Gas || Gas[0] == 0) return 0;
    return Gas[1];
}

STATIC UINT8 AcpiGetGasSpaceId(UINT8 *Gas) {
    if (!Gas || Gas[0] == 0) return 0xFF;
    return Gas[0];
}

STATIC VOID AcpiWriteGasRaw(UINT64 Addr, UINT8 SpaceId, UINT8 BitWidth,
                             UINT64 Value) {
    if (SpaceId == 0) {
        UINT64 Virt = PhysToVirt(Addr);
        if (!Virt) return;
        if (BitWidth <= 8) {
            *(VOLATILE UINT8 *)Virt = (UINT8)Value;
        } else if (BitWidth <= 16) {
            *(VOLATILE UINT16 *)Virt = (UINT16)Value;
        } else if (BitWidth <= 32) {
            *(VOLATILE UINT32 *)Virt = (UINT32)Value;
        } else {
            *(VOLATILE UINT64 *)Virt = Value;
        }
    } else if (SpaceId == 1) {
        if (BitWidth <= 8) {
            Outb((UINT16)Addr, (UINT8)Value);
        } else if (BitWidth <= 16) {
            Outw((UINT16)Addr, (UINT16)Value);
        } else if (BitWidth <= 32) {
            Outl((UINT16)Addr, (UINT32)Value);
        }
    }
}

STATIC UINT64 AcpiReadGasRaw(UINT64 Addr, UINT8 SpaceId, UINT8 BitWidth) {
    if (SpaceId == 0) {
        UINT64 Virt = PhysToVirt(Addr);
        if (!Virt) return 0;
        if (BitWidth <= 8)  return *(VOLATILE UINT8 *)Virt;
        if (BitWidth <= 16) return *(VOLATILE UINT16 *)Virt;
        if (BitWidth <= 32) return *(VOLATILE UINT32 *)Virt;
        return *(VOLATILE UINT64 *)Virt;
    } else if (SpaceId == 1) {
        if (BitWidth <= 8)  return Inb((UINT16)Addr);
        if (BitWidth <= 16) return Inw((UINT16)Addr);
        if (BitWidth <= 32) return Inl((UINT16)Addr);
    }
    return 0;
}

STATIC VOID AcpiWriteGas(UINT8 *Gas, UINT64 Value) {
    if (!Gas || Gas[0] == 0) return;
    UINT8 SpaceId = Gas[0];
    UINT8 BitWidth = Gas[1];
    UINT64 Addr = *(UINT64 *)(Gas + 4);
    if (SpaceId == 0 || SpaceId == 1) {
        AcpiWriteGasRaw(Addr, SpaceId, BitWidth, Value);
    }
}

/* ============================================================================
 * PM1 helpers
 * ========================================================================== */

STATIC UINT16 AcpiPm1ControlValue(UINT8 SlpTyp) {
    return ((UINT16)(SlpTyp & 0x07) << 10) | (1U << 13);
}

STATIC VOID AcpiDisableWakeEvents(VOID) {
    FADT *Fadt = GAcpi.Fadt;
    if (!Fadt) return;

    if (Fadt->Pm1aEvtBlk) Outw(Fadt->Pm1aEvtBlk + 2, 0x0000);
    if (Fadt->Pm1bEvtBlk) Outw(Fadt->Pm1bEvtBlk + 2, 0x0000);

    if (Fadt->Pm1aEvtBlk) Outw(Fadt->Pm1aEvtBlk, 0xFFFF);
    if (Fadt->Pm1bEvtBlk) Outw(Fadt->Pm1bEvtBlk, 0xFFFF);

    if (Fadt->Gpe0Blk && Fadt->Gpe0BlkLen) {
        UINT8 Len = Fadt->Gpe0BlkLen;
        UINT16 Gpe0Sts = Fadt->Gpe0Blk;
        UINT16 Gpe0En  = Fadt->Gpe0Blk + Len / 2;
        for (UINT16 Off = 0; Off + 2 <= Len / 2; Off += 2)
            Outw(Gpe0Sts + Off, 0xFFFF);
        for (UINT16 Off = 0; Off + 2 <= Len / 2; Off += 2)
            Outw(Gpe0En + Off, 0xFFFF);
    }
    if (Fadt->Gpe1Blk && Fadt->Gpe1BlkLen) {
        UINT8 Len = Fadt->Gpe1BlkLen;
        UINT16 Gpe1Sts = Fadt->Gpe1Blk;
        UINT16 Gpe1En  = Fadt->Gpe1Blk + Len / 2;
        for (UINT16 Off = 0; Off + 2 <= Len / 2; Off += 2)
            Outw(Gpe1Sts + Off, 0xFFFF);
        for (UINT16 Off = 0; Off + 2 <= Len / 2; Off += 2)
            Outw(Gpe1En + Off, 0xFFFF);
    }
}

STATIC VOID AcpiWritePm1Control(UINT8 SlpTyp) {
    FADT *Fadt = GAcpi.Fadt;
    UINT16 SleepValue = AcpiPm1ControlValue(SlpTyp);

    /* 1. Try FADT-provided PM1a_CNT block. */
    if (Fadt) {
        UINT64 Pm1aAddr = AcpiReadGas(Fadt->XPm1aCntBlk, NULLPTR);
        UINT8 Pm1aSpace = AcpiGetGasSpaceId(Fadt->XPm1aCntBlk);
        UINT8 Pm1aWidth = AcpiGetGasWidth(Fadt->XPm1aCntBlk);

        if (Pm1aAddr && (Pm1aSpace == 0 || Pm1aSpace == 1)) {
            AcpiWriteGasRaw(Pm1aAddr, Pm1aSpace,
                            Pm1aWidth ? Pm1aWidth : 16, SleepValue);
        } else if (Fadt->Pm1aCntBlk) {
            Outw(Fadt->Pm1aCntBlk, SleepValue);
        }

        UINT64 Pm1bAddr = AcpiReadGas(Fadt->XPm1bCntBlk, NULLPTR);
        UINT8 Pm1bSpace = AcpiGetGasSpaceId(Fadt->XPm1bCntBlk);
        UINT8 Pm1bWidth = AcpiGetGasWidth(Fadt->XPm1bCntBlk);

        if (Pm1bAddr && (Pm1bSpace == 0 || Pm1bSpace == 1)) {
            AcpiWriteGasRaw(Pm1bAddr, Pm1bSpace,
                            Pm1bWidth ? Pm1bWidth : 16, SleepValue);
        } else if (Fadt->Pm1bCntBlk) {
            Outw(Fadt->Pm1bCntBlk, SleepValue);
        }

        /* If FADT had valid addresses, we're done. */
        if ((Pm1aAddr || Fadt->Pm1aCntBlk) ||
            (Pm1bAddr || Fadt->Pm1bCntBlk)) {
            return;
        }
    }

    /* 2. Fallback: Chipset HAL (e.g. PIIX3 PM). */
    if (ChipsetPmIsReady()) {
        StdOutPrintf("acpi: FADT PM1a_CNT not available, "
                     "using chipset PM (base=0x%X)\n",
                     ChipsetPmGetBase());
        ChipsetPmWrite(0x04 /* PIIX3_PM1A_CNT */, SleepValue, 2);
    }
}

/* ============================================================================
 * Power management
 * ========================================================================== */

VOID AcpiReboot(VOID) {
    AmlValue Res;
    AmlValue Arg = AmlMakeInteger(5);
    AmlCallMethod("\\_PTS", 1, &Arg, &Res);

    if (GAcpi.Fadt) {
        FADT *Fadt = GAcpi.Fadt;
        UINT8 *ResetReg = Fadt->ResetReg;
        UINT8 ResetValue = Fadt->ResetValue;
        if (ResetReg[0] != 0) {
            UINT8 SpaceId = ResetReg[0];
            UINT8 BitWidth = ResetReg[1];
            UINT64 Addr = *(UINT64 *)(ResetReg + 4);
            if (SpaceId == 0 || SpaceId == 1) {
                AcpiWriteGasRaw(Addr, SpaceId, BitWidth, ResetValue);
            }
        }
    }

    /* Keyboard controller reset. */
    Outb(0x64, 0xFE);
    for (INT I = 0; I < 100000; I++) IoWait();

    /* Port 0xCF9 reset. */
    for (INT Attempt = 0; Attempt < 3; Attempt++) {
        Outb(0xCF9, 0x06);
        for (INT I = 0; I < 10000; I++) IoWait();
    }

    /* Chipset-specific reset (e.g. PIIX3 uses KBD reset internally). */
    if (ChipsetIsPresent()) {
        ChipsetReset();
        for (INT I = 0; I < 10000; I++) IoWait();
    }

    while (1) Halt();
}

VOID AcpiShutdown(VOID) {
    if (!GAcpi.Fadt && !ChipsetPmIsReady()) {
        while (1) Halt();
    }

    FADT *Fadt = GAcpi.Fadt;
    LocalInterruptsDisable();

    if (Fadt) {
        AmlValue Arg = AmlMakeInteger(5);
        AmlValue Res;
        AmlCallMethod("\\_PTS", 1, &Arg, &Res);
        AcpiDisableWakeEvents();
        for (INT I = 0; I < 10000; I++) IoWait();
    }

    UINT8 SlpTyp = 5;
    BOOL HaveAml = FALSE;

    if (Fadt) {
        HaveAml = AmlGetS5SlpTyp(&SlpTyp);
    }

    /* Build candidate list. */
    UINT8 Candidates[8];
    UINT8 NumCandidates = 0;

    if (HaveAml) Candidates[NumCandidates++] = SlpTyp;

    STATIC CONST UINT8 Fallbacks[] = { 5, 0, 7, 1, 4, 6 };
    for (UINT8 I = 0; I < sizeof(Fallbacks); I++) {
        if (HaveAml && Fallbacks[I] == SlpTyp) continue;
        if (NumCandidates >= sizeof(Candidates)) break;
        Candidates[NumCandidates++] = Fallbacks[I];
    }

    /* Try each candidate via FADT + AML path. */
    for (UINT8 Idx = 0; Idx < NumCandidates; Idx++) {
        AcpiWritePm1Control(Candidates[Idx]);
        for (INT I = 0; I < 200000; I++) IoWait();
    }

    /* If we get here, ACPI FADT path failed.
     * Try chipset PM shutdown as last resort. */
    if (ChipsetPmIsReady()) {
        StdOutPrintf("acpi: FADT shutdown failed, "
                     "trying chipset PM shutdown\n");
        ChipsetPmShutdown();
        /* If ChipsetPmShutdown returns, it also failed. */
    }

    while (1) Halt();
}

/* ============================================================================
 * Sleep
 * ========================================================================== */

STATIC VOID AcpiPrepareForSleep(UINT8 SleepState) {
    LocalInterruptsDisable();

    AmlValue Arg = AmlMakeInteger(SleepState);
    AmlValue Res;
    AmlCallMethod("\\_PTS", 1, &Arg, &Res);

    AcpiDisableWakeEvents();

    for (INT I = 0; I < 10000; I++) IoWait();
}

BOOL AcpiSleep(UINT8 SleepState) {
    if (SleepState < 1 || SleepState > 5) return FALSE;
    if (SleepState == 5) {
        AcpiShutdown();
        return TRUE;
    }

    BOOL HaveFadt = (GAcpi.Fadt != NULLPTR);
    BOOL HaveChipset = ChipsetPmIsReady();

    if (!HaveFadt && !HaveChipset) return FALSE;

    CHAR Name[5];
    SnPrintf(Name, sizeof(Name), "_S%u", SleepState);
    UINT8 SlpTyp = 0;
    BOOL HaveAml = FALSE;

    if (HaveFadt) {
        HaveAml = AmlGetSleepSlpTyp(Name, &SlpTyp);
    }

    if (!HaveAml) {
        /* Without AML, we don't know the SLP_TYP for this state.
         * Try chipset PM if available — PIIX3 uses standard SLP_TYP
         * values (1=S1, 3=S3, 4=S4). */
        if (HaveChipset) {
            StdOutPrintf("acpi: no AML for _S%u, trying chipset PM\n",
                         SleepState);
            ChipsetPmSleep(SleepState);
            /* If we return, sleep failed. */
            return FALSE;
        }
        return FALSE;
    }

    if (HaveFadt) {
        AcpiPrepareForSleep(SleepState);
        AcpiWritePm1Control(SlpTyp);
        for (INT I = 0; I < 200000; I++) IoWait();
    } else if (HaveChipset) {
        ChipsetPmSleep(SlpTyp);
        for (INT I = 0; I < 200000; I++) IoWait();
    }

    LocalInterruptsEnable();
    return FALSE;
}

/* ============================================================================
 * SysDevice
 * ========================================================================== */

SysDevice *AcpiGetSysDevice(VOID) {
    return GAcpiDevice;
}

STATIC SysDevice *AcpiCreateChild(CONST CHAR *Name,
                                   CONST CHAR *Desc,
                                   SysDeviceType Type) {
    SysDevice *Parent = GAcpiDevice;
    if (!Parent) Parent = SysDeviceGetRoot();
    if (!Parent) return NULLPTR;
    return SysDeviceCreate(Parent, Name, Desc, Type);
}

STATIC VOID AcpiRegBus(VOID) {
    SysDevice *Root = SysDeviceGetRoot();
    if (!Root) return;

    GAcpiDevice = SysDeviceCreate(Root, "ACPI", "ACPI bus", SYSDEV_TYPE_BUS);
    if (!GAcpiDevice) return;

    SysDeviceSetProp(GAcpiDevice, "revision",
                     GAcpi.UseXsdt ? "2.0+" : "1.0");
    SysDeviceSetPropHex(GAcpiDevice, "rsdp", (UINT64)(UINTPTR)GAcpi.Rsdp);

    if (GAcpi.Xsdt) {
        SysDeviceSetPropHex(GAcpiDevice, "xsdt", (UINT64)(UINTPTR)GAcpi.Xsdt);
    } else if (GAcpi.Rsdt) {
        SysDeviceSetPropHex(GAcpiDevice, "rsdt", (UINT64)(UINTPTR)GAcpi.Rsdt);
    }

    SysDeviceSetPropU32(GAcpiDevice, "ssdt_count", (UINT32)GAcpi.SsdtCount);
    SysDeviceSetPropU32(GAcpiDevice, "table_count", GAcpi.Registry.Count);
    SysDeviceSetState(GAcpiDevice, SYSDEV_STATE_ENABLED);

    KDriver *Drv = KDriverFindByName("ACPI");
    if (Drv) SysDeviceBindDriver(GAcpiDevice, Drv);
}

STATIC VOID AcpiRegFadt(VOID) {
    if (!GAcpi.Fadt) return;
    FADT *F = GAcpi.Fadt;

    SysDevice *Pm = AcpiCreateChild("PM", "ACPI Power Management",
                                     SYSDEV_TYPE_POWER);
    if (!Pm) return;

    if (F->Pm1aEvtBlk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->Pm1aEvtBlk, F->Pm1EvtLen);
        SysDeviceSetPropHex(Pm, "pm1a_evt_blk", F->Pm1aEvtBlk);
    }
    if (F->Pm1bEvtBlk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->Pm1bEvtBlk, F->Pm1EvtLen);
        SysDeviceSetPropHex(Pm, "pm1b_evt_blk", F->Pm1bEvtBlk);
    }
    if (F->Pm1aCntBlk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->Pm1aCntBlk, F->Pm1CntLen);
        SysDeviceSetPropHex(Pm, "pm1a_cnt_blk", F->Pm1aCntBlk);
    }
    if (F->Pm1bCntBlk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->Pm1bCntBlk, F->Pm1CntLen);
        SysDeviceSetPropHex(Pm, "pm1b_cnt_blk", F->Pm1bCntBlk);
    }
    if (F->PmTmrBlk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->PmTmrBlk, F->PmTmrLen);
        SysDeviceSetPropHex(Pm, "pm_tmr_blk", F->PmTmrBlk);
    }
    if (F->Gpe0Blk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->Gpe0Blk, F->Gpe0BlkLen);
        SysDeviceSetPropHex(Pm, "gpe0_blk", F->Gpe0Blk);
    }
    if (F->Gpe1Blk) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IO, F->Gpe1Blk, F->Gpe1BlkLen);
        SysDeviceSetPropHex(Pm, "gpe1_blk", F->Gpe1Blk);
    }
    if (F->SciInt) {
        SysDeviceAddResource(Pm, SYSDEV_RES_IRQ, F->SciInt, 1);
        SysDeviceSetPropU32(Pm, "sci_irq", F->SciInt);
    }
    SysDeviceSetPropU32(Pm, "pm_profile", F->PreferredPmProfile);
    SysDeviceSetPropU32(Pm, "flags", F->Flags);

    if (F->ResetReg[0] != 0) {
        SysDeviceSetPropHex(Pm, "reset_addr", *(UINT64 *)(F->ResetReg + 4));
        SysDeviceSetPropU32(Pm, "reset_space", F->ResetReg[0]);
        SysDeviceSetPropU32(Pm, "reset_value", F->ResetValue);
    }
    if (GAcpi.Dsdt) {
        SysDeviceSetPropHex(Pm, "dsdt", (UINT64)(UINTPTR)GAcpi.Dsdt);
    }

    SysDeviceSetState(Pm, SYSDEV_STATE_ENABLED);
}

STATIC VOID AcpiRegMadt(VOID) {
    if (!GAcpi.Madt) return;

    SysDevice *Madt = AcpiCreateChild("MADT",
                                       "Multiple APIC Description Table",
                                       SYSDEV_TYPE_BUS);
    if (!Madt) return;

    SysDeviceSetPropHex(Madt, "local_apic_addr",
                        GAcpi.Madt->LocalApicAddress);
    SysDeviceSetPropU32(Madt, "flags", GAcpi.Madt->Flags);
    SysDeviceSetPropU32(Madt, "cpu_count", GAcpi.Apic.ProcessorCount);
    SysDeviceSetPropU32(Madt, "ioapic_count", GAcpi.Apic.IoApicCount);
    SysDeviceSetPropU32(Madt, "override_count", GAcpi.Apic.IntOverrideCount);

    SysDeviceSetState(Madt, SYSDEV_STATE_ENABLED);
}

STATIC VOID AcpiRegMcfg(VOID) {
    if (!GAcpi.Mcfg) return;

    SysDevice *Dev = AcpiCreateChild("MCFG",
                                      "PCIe Memory Mapped Config",
                                      SYSDEV_TYPE_BUS);
    if (!Dev) return;

    SysDeviceSetPropHex(Dev, "mcfg_addr", (UINT64)(UINTPTR)GAcpi.Mcfg);
    SysDeviceSetPropU32(Dev, "length", GAcpi.Mcfg->Header.Length);
    SysDeviceSetState(Dev, SYSDEV_STATE_ENABLED);
}

STATIC VOID AcpiRegIommu(VOID) {
    if (!GAcpi.Iommu.Present) return;

    CONST CHAR *KindStr =
        (GAcpi.Iommu.Kind == ACPI_IOMMU_INTEL_VTD) ? "VT-d" :
        (GAcpi.Iommu.Kind == ACPI_IOMMU_AMD_VI)    ? "AMD-Vi" : "unknown";

    SysDevice *Iommu = AcpiCreateChild("IOMMU", "I/O Memory Management Unit",
                                        SYSDEV_TYPE_INTERRUPT);
    if (!Iommu) return;

    SysDeviceSetProp(Iommu, "kind", KindStr);
    SysDeviceSetPropU32(Iommu, "units", GAcpi.Iommu.UnitCount);
    SysDeviceSetPropU32(Iommu, "rmrr", GAcpi.Iommu.RmrrCount);
    SysDeviceSetPropU32(Iommu, "intr_remap",
                        GAcpi.Iommu.InterruptRemapping ? 1 : 0);

    for (UINT32 I = 0; I < GAcpi.Iommu.UnitCount; I++) {
        CHAR Name[16];
        SnPrintf(Name, sizeof(Name), "UNIT%u", I);
        SysDevice *Unit = SysDeviceCreate(Iommu, Name, "IOMMU unit",
                                          SYSDEV_TYPE_INTERRUPT);
        if (!Unit) continue;

        AcpiIommuUnit *U = &GAcpi.Iommu.Units[I];
        SysDeviceAddResource(Unit, SYSDEV_RES_MMIO, U->MmioPhys, U->MmioSize);
        SysDeviceSetPropHex(Unit, "mmio_phys", U->MmioPhys);
        SysDeviceSetPropU32(Unit, "segment", U->Segment);
        SysDeviceSetPropHex(Unit, "flags", U->Flags);
        SysDeviceSetPropU32(Unit, "covers_all", U->CoversAll ? 1 : 0);
        SysDeviceSetPropU32(Unit, "scopes", U->ScopeCount);
        if (U->Kind == ACPI_IOMMU_AMD_VI) {
            SysDeviceSetPropHex(Unit, "device_id", U->DeviceId);
            SysDeviceSetPropHex(Unit, "efr", U->Efr);
            SysDeviceSetPropHex(Unit, "efr2", U->Efr2);
        }
    }

    SysDeviceSetState(Iommu, SYSDEV_STATE_ENABLED);
}

/*
 * Generic table registration: expose every table in the registry
 * under ACPI/<SIG>[n], so `sysdev tree` shows DMAR, SRAT, NFIT, ...
 * even when no driver is attached to them.
 */
STATIC VOID AcpiRegAllTables(VOID) {
    UINT32 SigCounter[ACPI_TABLE_MAX] = {0};

    for (UINT32 I = 0; I < GAcpi.Registry.Count; I++) {
        SDTHeader *T = GAcpi.Registry.Tables[I];
        UINT32 SigIdx = 0;

        /* Skip typed devices already registered by hand. */
        if (MemCmp(T->Signature, "FACP", 4) == 0) continue;
        if (MemCmp(T->Signature, "APIC", 4) == 0) continue;
        if (MemCmp(T->Signature, "MCFG", 4) == 0) continue;
        if (MemCmp(T->Signature, "DMAR", 4) == 0) continue;
        if (MemCmp(T->Signature, "IVRS", 4) == 0) continue;

        /* Count occurrences of this signature seen so far, so that
         * SSDT[0], SSDT[1], ... all get a distinct SysDevice name. */
        for (UINT32 K = 0; K < I; K++) {
            if (MemCmp(GAcpi.Registry.Tables[K]->Signature,
                       T->Signature, 4) == 0) {
                SigIdx++;
            }
        }

        CHAR Name[16];
        CHAR Sig[5] = {
            T->Signature[0], T->Signature[1],
            T->Signature[2], T->Signature[3], '\0'
        };
        if (SigIdx == 0) {
            SnPrintf(Name, sizeof(Name), "%.4s", Sig);
        } else {
            SnPrintf(Name, sizeof(Name), "%.4s%u", Sig, SigIdx);
        }

        SysDevice *Dev = AcpiCreateChild(Name, "ACPI table", SYSDEV_TYPE_BUS);
        if (!Dev) continue;

        SysDeviceSetProp(Dev, "signature", Sig);
        SysDeviceSetPropHex(Dev, "address", (UINT64)(UINTPTR)T);
        SysDeviceSetPropU32(Dev, "length", T->Length);
        SysDeviceSetPropU32(Dev, "revision", T->Revision);
        SysDeviceSetState(Dev, SYSDEV_STATE_ENABLED);

        (VOID)SigCounter;
    }
}

SysDevice *AcpiRegisterSysDevices(VOID) {
    if (GAcpiDevice) return GAcpiDevice;
    if (!SysDeviceGetRoot()) return NULLPTR;

    AcpiRegBus();
    AcpiRegFadt();
    AcpiRegMadt();
    AcpiRegMcfg();
    AcpiRegIommu();
    AcpiRegAllTables();

    return GAcpiDevice;
}

/* ============================================================================
 * Diagnostics
 * ========================================================================== */

VOID AcpiDumpTables(VOID) {
    StdOutPrintf("acpi: %u table(s) in registry\n", GAcpi.Registry.Count);
    for (UINT32 I = 0; I < GAcpi.Registry.Count; I++) {
        SDTHeader *T = GAcpi.Registry.Tables[I];
        CHAR Sig[5] = {
            T->Signature[0], T->Signature[1],
            T->Signature[2], T->Signature[3], '\0'
        };
        StdOutPrintf("  [%02u] %.4s rev=%u len=%u oem=%.6s\n",
                      I, Sig, T->Revision, T->Length, T->OemId);
    }
}