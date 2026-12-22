/** @file
  Accessors for the BOOT0-filled BL33 image head.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>
#include <Library/SunxiBootInfoLib.h>

SUNXI_BOOT_HEAD *
EFIAPI
SunxiGetBootHead (
  VOID
  )
{
  SUNXI_BOOT_HEAD  *Head;

  Head = (SUNXI_BOOT_HEAD *)(UINTN)FixedPcdGet64 (PcdFdBaseAddress);
  if (CompareMem (Head->BootHead.Magic, SUNXI_BOOT_HEAD_MAGIC, sizeof (SUNXI_BOOT_HEAD_MAGIC)) != 0) {
    return NULL;
  }

  return Head;
}

VOID *
EFIAPI
SunxiGetFirmwareFdt (
  VOID
  )
{
  SUNXI_BOOT_HEAD  *Head;
  VOID             *Fdt;
  UINT32           Offset;

  Head = SunxiGetBootHead ();
  if (Head == NULL) {
    return NULL;
  }

  Offset = (UINT32)Head->BootData.DtbOffset;
  if ((Offset == 0) || (Offset >= FixedPcdGet32 (PcdFdSize))) {
    return NULL;
  }

  Fdt = (UINT8 *)Head + Offset;
  if (FdtCheckHeader (Fdt) != 0) {
    return NULL;
  }

  return Fdt;
}

UINT64
EFIAPI
SunxiGetDramSize (
  VOID
  )
{
  SUNXI_BOOT_HEAD  *Head;

  Head = SunxiGetBootHead ();
  if (Head == NULL) {
    return 0;
  }

  return MultU64x32 (SIZE_1MB, Head->BootData.DramScanSize);
}

SUNXI_BOOT_MEDIA
EFIAPI
SunxiGetBootMedia (
  VOID
  )
{
  SUNXI_BOOT_HEAD  *Head;

  Head = SunxiGetBootHead ();
  if (Head == NULL) {
    return SunxiBootMediaUnknown;
  }

  if (Head->BootData.WorkMode == SUNXI_WORK_MODE_USB_PRODUCT) {
    return SunxiBootMediaUsbFel;
  }

  switch (Head->BootData.StorageType) {
    case SUNXI_STORAGE_SD:
    case SUNXI_STORAGE_SD1:
      return SunxiBootMediaSd;
    case SUNXI_STORAGE_EMMC:
    case SUNXI_STORAGE_EMMC0:
    case SUNXI_STORAGE_EMMC3:
      return SunxiBootMediaEmmc;
    case SUNXI_STORAGE_UFS:
      return SunxiBootMediaUfs;
    case SUNXI_STORAGE_NOR:
      return SunxiBootMediaSpiNor;
    case SUNXI_STORAGE_SPI_NAND:
      return SunxiBootMediaSpiNand;
    case SUNXI_STORAGE_NAND:
      return SunxiBootMediaNand;
    default:
      return SunxiBootMediaUnknown;
  }
}

CONST CHAR8 *
EFIAPI
SunxiBootMediaName (
  IN SUNXI_BOOT_MEDIA  Media
  )
{
  STATIC CONST CHAR8 *CONST  Names[SunxiBootMediaMax] = {
    "unknown", "SD", "eMMC", "UFS", "SPI NOR", "SPI NAND", "NAND", "USB (FEL)"
  };

  return (Media < SunxiBootMediaMax) ? Names[Media] : Names[0];
}

SUNXI_BOOT_INFO *
EFIAPI
SunxiGetBootInfoHob (
  VOID
  )
{
  VOID  *Hob;

  Hob = GetFirstGuidHob (&gSunxiBootInfoHobGuid);
  if ((Hob == NULL) || (GET_GUID_HOB_DATA_SIZE (Hob) < sizeof (SUNXI_BOOT_INFO))) {
    return NULL;
  }

  return GET_GUID_HOB_DATA (Hob);
}

VOID
EFIAPI
SunxiGetDramRange (
  OUT UINT64  *DramBase,
  OUT UINT64  *DramSize
  )
{
  VOID    *Fdt;
  UINT64  DtBase;
  UINT64  DtSize;

  *DramBase = FixedPcdGet64 (PcdSystemMemoryBase);
  DtSize    = FixedPcdGet64 (PcdSystemMemorySize);

  Fdt = SunxiGetFirmwareFdt ();
  if ((Fdt != NULL) && !EFI_ERROR (FdtHelperGetMemory (Fdt, 0, &DtBase, &DtSize))) {
    *DramBase = DtBase;
  } else {
    DEBUG ((DEBUG_WARN, "%a: no /memory in firmware DT, using PCDs\n", __func__));
    DtSize = FixedPcdGet64 (PcdSystemMemorySize);
  }

  // The SEC stack/UEFI region placement is fixed at build time.
  ASSERT (*DramBase == FixedPcdGet64 (PcdSystemMemoryBase));

  *DramSize = SunxiGetDramSize ();
  if (*DramSize == 0) {
    DEBUG ((DEBUG_WARN, "%a: BOOT0 did not report the DRAM size, using DT\n", __func__));
    *DramSize = DtSize;
  }

  if (*DramSize < FixedPcdGet64 (PcdSystemMemorySize)) {
    DEBUG ((DEBUG_ERROR, "%a: DRAM 0x%lx below PcdSystemMemorySize\n", __func__, *DramSize));
    *DramSize = FixedPcdGet64 (PcdSystemMemorySize);
  }
}
