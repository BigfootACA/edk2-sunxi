/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Madt.h"

#define MADT_TABLE_REVISION  5

#define MADT_GIC_VERSION_V3  3
#define MADT_GIC_VERSION_V4  4

#define MADT_GICR_DEFAULT_STRIDE  0x20000
#define MADT_GICR_V4_STRIDE       0x40000

typedef struct {
  UINT64     GicdBase;
  UINT64     GicrBase;
  UINT64     GicrSize;
  UINT64     GicrStride;
  UINT8      Version;
  UINT32     PerfInterrupt;
  UINT32     MaintenanceInterrupt;
  BOOLEAN    HasMsiFrame;
  UINT64     MsiFrameBase;
  UINT32     MsiSpiBase;
  UINT32     MsiSpiCount;
} MADT_GIC;

STATIC CONST MADT_GICC  mMadtGiccTemplate = {
  .Type                   = EFI_ACPI_6_5_GIC,
  .Length                 = sizeof (MADT_GICC),
  .ParkingProtocolVersion = 0,
  .ParkedAddress          = 0,
  .PhysicalBaseAddress    = 0,
  .GICV                   = 0,
  .GICH                   = 0,
  .SpeOverflowInterrupt   = 0,
};

STATIC
EFI_STATUS
MadtReadGic (
  IN  CONST VOID  *Fdt,
  OUT MADT_GIC    *Gic
  )
{
  CONST UINT32 *Ranges;
  EFI_STATUS Status;
  INT32 Node, Pmu, Length;
  ZeroMem (Gic, sizeof (*Gic));
  Node = AcpiDtFindCompatible (Fdt, "arm,gic-v3");
  if (Node < 0) return EFI_NOT_FOUND;
  Status = AcpiDtGetReg (Fdt, Node, 0, &Gic->GicdBase, NULL);
  if (EFI_ERROR (Status)) return Status;
  Status = AcpiDtGetReg (Fdt, Node, 1, &Gic->GicrBase, &Gic->GicrSize);
  if (EFI_ERROR (Status)) return Status;
  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "redistributor-stride", &Gic->GicrStride)) ||
      (Gic->GicrStride == 0)) {
    Gic->GicrStride = MADT_GICR_DEFAULT_STRIDE;
    DEBUG ((DEBUG_WARN, "%a: no redistributor-stride; assuming 0x%lx\n", __func__, Gic->GicrStride));
  }
  Gic->Version = (Gic->GicrStride >= MADT_GICR_V4_STRIDE) ? MADT_GIC_VERSION_V4 : MADT_GIC_VERSION_V3;
  if (EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 0, &Gic->MaintenanceInterrupt, NULL)))
    DEBUG ((DEBUG_WARN, "%a: the controller declares no maintenance PPI\n", __func__));
  Pmu = AcpiDtFindCompatible (Fdt, "arm,armv8-pmuv3");
  if (Pmu >= 0)
    if (EFI_ERROR (AcpiDtGetInterrupt (Fdt, Pmu, 0, &Gic->PerfInterrupt, NULL)))
      Gic->PerfInterrupt = 0;

  Ranges = fdt_getprop (Fdt, Node, "mbi-ranges", &Length);
  if (!Ranges || (Length < (INT32)(2 * sizeof (UINT32)))) return EFI_SUCCESS;
  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "mbi-alias", &Gic->MsiFrameBase))) {
    DEBUG ((DEBUG_WARN, "%a: mbi-ranges without mbi-alias; no MSI frame\n", __func__));
    return EFI_SUCCESS;
  }
  Gic->HasMsiFrame = TRUE;
  Gic->MsiSpiBase = fdt32_to_cpu (Ranges[0]);
  Gic->MsiSpiCount = fdt32_to_cpu (Ranges[1]);
  if (Length > (INT32)(2 * sizeof (UINT32)))
    DEBUG ((DEBUG_WARN, "%a: mbi-ranges has more than one range; only the first is published\n", __func__));
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
GenerateMadt (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_6_5_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER *Madt;
  EFI_ACPI_6_5_GIC_DISTRIBUTOR_STRUCTURE *Gicd;
  EFI_ACPI_6_5_GIC_MSI_FRAME_STRUCTURE *MsiFrame;
  CONST ACPI_CORE *Core;
  MADT_GICC *Gicc;
  MADT_GIC Gic;
  UINT64 GicrBase;
  UINT8 *Ptr;
  UINTN Length, Index;
  CONST ACPI_TOPOLOGY *Topology = &Context->Topology;
  EFI_STATUS Status = MadtReadGic (Context->Fdt, &Gic);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: the tree does not describe a GICv3: %r\n", __func__, Status));
    return EFI_UNSUPPORTED;
  }
  Length = sizeof (*Madt) + (sizeof (MADT_GICC) * Topology->CoreCount) + sizeof (*Gicd)
           + (Gic.HasMsiFrame ? sizeof (*MsiFrame) : 0);
  if (!(Madt = AllocateZeroPool (Length))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    &Madt->Header,
    EFI_ACPI_6_5_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE,
    (UINT32)Length,
    MADT_TABLE_REVISION,
    ACPI_CREATOR_ID_INTL
  );
  Madt->LocalApicAddress = 0;
  Madt->Flags = 0;
  Ptr = (UINT8 *)(Madt + 1);
  for (Index = 0; Index < Topology->CoreCount; Index++) {
    Core = &Topology->Cores[Index];
    Gicc = (MADT_GICC *)Ptr;
    GicrBase = Gic.GicrBase + (Gic.GicrStride * Index);
    if (GicrBase >= Gic.GicrBase + Gic.GicrSize) {
      DEBUG ((
        DEBUG_ERROR,
        "%a: core %u wants a redistributor at 0x%lx, past the end of the region\n",
        __func__, Core->Uid, GicrBase
      ));
      FreePool (Madt);
      return EFI_UNSUPPORTED;
    }
    CopyMem (Gicc, &mMadtGiccTemplate, sizeof (*Gicc));
    Gicc->CPUInterfaceNumber            = Core->Uid;
    Gicc->AcpiProcessorUid              = Core->Uid;
    Gicc->Flags                         = Core->Enabled ? EFI_ACPI_6_5_GIC_ENABLED : 0;
    Gicc->GICRBaseAddress               = GicrBase;
    Gicc->MPIDR                         = Core->Mpidr;
    Gicc->ProcessorPowerEfficiencyClass = (UINT8)Core->Cluster;
    Gicc->PerformanceInterruptGsiv      = Gic.PerfInterrupt;
    Gicc->VGICMaintenanceInterrupt      = Gic.MaintenanceInterrupt;
    Ptr += sizeof (MADT_GICC);
  }
  Gicd = (EFI_ACPI_6_5_GIC_DISTRIBUTOR_STRUCTURE *)Ptr;
  Gicd->Type                = EFI_ACPI_6_5_GICD;
  Gicd->Length              = sizeof (*Gicd);
  Gicd->GicId               = 0;
  Gicd->PhysicalBaseAddress = Gic.GicdBase;
  Gicd->SystemVectorBase    = 0;
  Gicd->GicVersion          = Gic.Version;
  Ptr += sizeof (*Gicd);
  if (Gic.HasMsiFrame) {
    MsiFrame = (EFI_ACPI_6_5_GIC_MSI_FRAME_STRUCTURE *)Ptr;
    MsiFrame->Type                = EFI_ACPI_6_5_GIC_MSI_FRAME;
    MsiFrame->Length              = sizeof (*MsiFrame);
    MsiFrame->GicMsiFrameId       = 0;
    MsiFrame->PhysicalBaseAddress = Gic.MsiFrameBase;
    MsiFrame->Flags               = EFI_ACPI_6_5_SPI_COUNT_BASE_SELECT;
    MsiFrame->SPICount            = Gic.MsiSpiCount;
    MsiFrame->SPIBase             = Gic.MsiSpiBase;
    Ptr += sizeof (*MsiFrame);
  }
  ASSERT ((UINTN)(Ptr - (UINT8 *)Madt) == Length);
  DEBUG ((
    DEBUG_INFO,
    "%a: %u cores (%u enabled), GICv%u at 0x%lx, PMU PPI %u, maintenance PPI %u, MSI frame %a\n",
    __func__,
    (UINT32)Topology->CoreCount, (UINT32)AcpiTopologyEnabledCount (Topology),
    Gic.Version, Gic.GicdBase, Gic.PerfInterrupt, Gic.MaintenanceInterrupt,
    Gic.HasMsiFrame ? "yes" : "none"
  ));
  *Table = &Madt->Header;
  return EFI_SUCCESS;
}
