/** @file
  ArmPlatformLib for Allwinner SoCs.

  The memory map is derived at runtime: the DRAM base comes from the
  firmware device tree's /memory node, the DRAM size from the value BOOT0
  wrote into the BL33 head, and everything below DRAM is mapped as device
  memory.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiPei.h>
#include <Library/ArmLib.h>
#include <Library/ArmPlatformLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PcdLib.h>
#include <Library/SunxiBootInfoLib.h>
#include <Library/BaseLib.h>
#include <Library/FdtLib.h>
#include <Ppi/ArmMpCoreInfo.h>

#define MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS  4

//
// x0-x3 as received from BL31, filled in by ArmPlatformPeiBootAction.
//
UINT64  mSunxiEntryArgs[4];

EFI_BOOT_MODE
ArmPlatformGetBootMode (
  VOID
  )
{
  return BOOT_WITH_FULL_CONFIGURATION;
}

RETURN_STATUS
ArmPlatformInitialize (
  IN  UINTN  MpId
  )
{
  return RETURN_SUCCESS;
}

//
// MP core table, built from the firmware DT's /cpus (reg = MPIDR).
// Secondary cores are started through PSCI, so no mailboxes are used.
//
#define SUNXI_MAX_CORES  16

STATIC ARM_CORE_INFO  mSunxiCoreInfo[SUNXI_MAX_CORES];
STATIC UINTN          mSunxiCoreCount;

STATIC
VOID
SunxiBuildCoreInfo (
  VOID
  )
{
  VOID          *Fdt;
  INT32         Cpus;
  INT32         Node;
  INT32         Len;
  CONST UINT32  *Prop;
  UINT32        AddrCells;
  UINT64        Mpidr;

  Fdt = SunxiGetFirmwareFdt ();
  if (Fdt == NULL) {
    return;
  }

  Cpus = FdtPathOffset (Fdt, "/cpus");
  if (Cpus < 0) {
    return;
  }

  Prop      = FdtGetProp (Fdt, Cpus, "#address-cells", &Len);
  AddrCells = (Prop != NULL && Len == 4) ? Fdt32ToCpu (*Prop) : 2;

  for (Node = FdtFirstSubnode (Fdt, Cpus);
       Node >= 0 && mSunxiCoreCount < SUNXI_MAX_CORES;
       Node = FdtNextSubnode (Fdt, Node))
  {
    Prop = FdtGetProp (Fdt, Node, "device_type", &Len);
    if ((Prop == NULL) || (AsciiStrCmp ((CONST CHAR8 *)Prop, "cpu") != 0)) {
      continue;
    }

    Prop = FdtGetProp (Fdt, Node, "reg", &Len);
    if ((Prop == NULL) || (Len < (INT32)(AddrCells * 4))) {
      continue;
    }

    Mpidr = Fdt32ToCpu (Prop[0]);
    if (AddrCells == 2) {
      Mpidr = (Mpidr << 32) | Fdt32ToCpu (Prop[1]);
    }

    mSunxiCoreInfo[mSunxiCoreCount++].Mpidr = Mpidr;
  }
}

STATIC
EFI_STATUS
SunxiGetMpCoreInfo (
  OUT UINTN          *CoreCount,
  OUT ARM_CORE_INFO  **ArmCoreTable
  )
{
  if (mSunxiCoreCount == 0) {
    SunxiBuildCoreInfo ();
  }

  if (mSunxiCoreCount == 0) {
    return EFI_NOT_FOUND;
  }

  *CoreCount    = mSunxiCoreCount;
  *ArmCoreTable = mSunxiCoreInfo;
  return EFI_SUCCESS;
}

STATIC ARM_MP_CORE_INFO_PPI  mSunxiMpCoreInfoPpi = { SunxiGetMpCoreInfo };

STATIC EFI_PEI_PPI_DESCRIPTOR  mSunxiPlatformPpiTable[] = {
  {
    EFI_PEI_PPI_DESCRIPTOR_PPI | EFI_PEI_PPI_DESCRIPTOR_TERMINATE_LIST,
    &gArmMpCoreInfoPpiGuid,
    &mSunxiMpCoreInfoPpi
  }
};

VOID
ArmPlatformGetPlatformPpiList (
  OUT UINTN                   *PpiListSize,
  OUT EFI_PEI_PPI_DESCRIPTOR  **PpiList
  )
{
  *PpiListSize = sizeof (mSunxiPlatformPpiTable);
  *PpiList     = mSunxiPlatformPpiTable;
}

VOID
ArmPlatformGetVirtualMemoryMap (
  OUT ARM_MEMORY_REGION_DESCRIPTOR  **VirtualMemoryMap
  )
{
  ARM_MEMORY_REGION_DESCRIPTOR  *Map;
  UINT64                        DramBase;
  UINT64                        DramSize;
  UINT64                        FixedTop;
  UINTN                         Index;

  SunxiGetDramRange (&DramBase, &DramSize);

  //
  // MemoryInitPeiLib describes [PcdSystemMemoryBase, +PcdSystemMemorySize);
  // describe whatever BOOT0 found beyond that.
  //
  FixedTop = FixedPcdGet64 (PcdSystemMemoryBase) + FixedPcdGet64 (PcdSystemMemorySize);
  if (DramBase + DramSize > FixedTop) {
    BuildResourceDescriptorHob (
      EFI_RESOURCE_SYSTEM_MEMORY,
      EFI_RESOURCE_ATTRIBUTE_PRESENT |
      EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
      EFI_RESOURCE_ATTRIBUTE_WRITE_COMBINEABLE |
      EFI_RESOURCE_ATTRIBUTE_WRITE_THROUGH_CACHEABLE |
      EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE |
      EFI_RESOURCE_ATTRIBUTE_TESTED,
      FixedTop,
      DramBase + DramSize - FixedTop
      );
  }

  Map = AllocatePages (EFI_SIZE_TO_PAGES (sizeof (*Map) * MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS));
  ASSERT (Map != NULL);
  if (Map == NULL) {
    *VirtualMemoryMap = NULL;
    return;
  }

  Index = 0;

  // Everything below DRAM is SRAM/MMIO on sunxi.
  Map[Index].PhysicalBase = 0;
  Map[Index].VirtualBase  = 0;
  Map[Index].Length       = DramBase;
  Map[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Index++;

  Map[Index].PhysicalBase = DramBase;
  Map[Index].VirtualBase  = DramBase;
  Map[Index].Length       = DramSize;
  Map[Index].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Index++;

  ZeroMem (&Map[Index], sizeof (Map[Index]));

  DEBUG ((
    DEBUG_INFO,
    "Sunxi: DRAM 0x%lx-0x%lx (%lu MiB), boot media %a, EL%u, x0-x3 %lx %lx %lx %lx\n",
    DramBase,
    DramBase + DramSize - 1,
    DramSize >> 20,
    SunxiBootMediaName (SunxiGetBootMedia ()),
    (UINT32)(ArmReadCurrentEL () >> 2),
    mSunxiEntryArgs[0],
    mSunxiEntryArgs[1],
    mSunxiEntryArgs[2],
    mSunxiEntryArgs[3]
    ));

  *VirtualMemoryMap = Map;
}
