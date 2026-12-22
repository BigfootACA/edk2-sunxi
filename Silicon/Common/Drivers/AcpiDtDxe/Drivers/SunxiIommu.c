/** @file
  A733 IOMMU (\_SB.IOM0, RADXA030) for sunxi_iommu: two instances, one
  page table, every master bypassed at hand-off. Not published unless the
  bus clocks and resets boot0 set are on: reading it otherwise hangs.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define IOMMU_HID          "RADXA030"
#define IOMMU_NAME         "IOM0"
#define IOMMU_MIN_SIZE     0x20000
#define IOMMU_INSTANCE     0x10000
#define IOMMU_VERSION      0x0000
#define IOMMU_ENABLE       0x0014
#define IOMMU_MIN_VERSION  0x14     // range TLB / page-table-cache invalidation

#define CCU_IOMMU0_BGR     0x058C
#define CCU_IOMMU1_BGR     0x05B4
#define CCU_IOMMU_BGR_ON   (BIT16 | BIT2 | BIT1 | BIT0)
#define CCU_MBUS_MASTER    0x05E0
#define CCU_MBUS_IOMMU     (BIT1 | BIT0)

STATIC
BOOLEAN
IommuClocked (
  IN CONST VOID  *Fdt
  )
{
  INT32   Ccu;
  UINT64  Base, Size;
  UINT32  Bgr0, Bgr1, Mbus;

  Ccu = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,sun60iw2-ccu");
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &Base, &Size)) || (Size < CCU_MBUS_MASTER + 4)) {
    return FALSE;
  }

  Bgr0 = MmioRead32 ((UINTN)Base + CCU_IOMMU0_BGR);
  Bgr1 = MmioRead32 ((UINTN)Base + CCU_IOMMU1_BGR);
  Mbus = MmioRead32 ((UINTN)Base + CCU_MBUS_MASTER);
  if (((Bgr0 & CCU_IOMMU_BGR_ON) != CCU_IOMMU_BGR_ON) ||
      ((Bgr1 & CCU_IOMMU_BGR_ON) != CCU_IOMMU_BGR_ON) ||
      ((Mbus & CCU_MBUS_IOMMU) != CCU_MBUS_IOMMU))
  {
    DEBUG ((DEBUG_ERROR, "%a: IOMMU clocks / resets off (0x%08x 0x%08x MBUS 0x%08x)\n", __func__, Bgr0, Bgr1, Mbus));
    return FALSE;
  }

  return TRUE;
}

STATIC
VOID
IommuAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size;
  UINTN       Count = 0;
  UINT32      Version0, Version1, Enable1;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one IOMMU is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < IOMMU_MIN_SIZE)) {
    DEBUG ((DEBUG_ERROR, "%a: IOMMU reg unusable; IOM0 not published\n", __func__));
    return;
  }

  if (!IommuClocked (Fdt)) {
    DEBUG ((DEBUG_ERROR, "%a: IOM0 not published\n", __func__));
    return;
  }

  Version0 = MmioRead32 ((UINTN)Base + IOMMU_VERSION) & 0xFF;
  Version1 = MmioRead32 ((UINTN)Base + IOMMU_INSTANCE + IOMMU_VERSION) & 0xFF;
  Enable1  = MmioRead32 ((UINTN)Base + IOMMU_INSTANCE + IOMMU_ENABLE);
  if ((Version0 < IOMMU_MIN_VERSION) || (Version1 != Version0)) {
    DEBUG ((DEBUG_ERROR, "%a: IOMMU versions 0x%x / 0x%x unsupported; IOM0 not published\n", __func__,
      Version0, Version1));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: IOMMU resources cannot be described; IOM0 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", IOMMU_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, IOMMU_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, IOMMU_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx, version 0x%x, instance 1 enable %u\n", __func__,
    IOMMU_NAME, IOMMU_HID, fdt_get_name (Fdt, Node, NULL), Base, Size, Version0, Enable1));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mIommuCompatible[] = {
  "allwinner,iommu-v20",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiIommu = {
  .Name       = "sunxi IOMMU",
  .Compatible = mIommuCompatible,
  .Add        = IommuAdd
};
