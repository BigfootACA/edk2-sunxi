/** @file
  Declare device tree (not ACPI) as the OS hardware description and tidy up
  the vendor /chosen node before EmbeddedPkg's FdtClientDxe exposes the tree
  through the gFdtTableGuid configuration table.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Guid/PlatformHasDeviceTree.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/SunxiBootInfoLib.h>
#include <Library/UefiBootServicesTableLib.h>

//
// Vendor BSP /chosen properties that only make sense with the vendor
// u-boot: its bootargs, and empty placeholders it would have filled in.
// The EFI stub / bootloader provides its own values.
//
STATIC CONST CHAR8 *CONST  mStaleChosenProps[] = {
  "bootargs",
  "linux,initrd-start",
  "linux,initrd-end",
  "rng-seed",
  "kaslr-seed",
  NULL
};

STATIC
VOID
FixupChosen (
  IN VOID  *Fdt
  )
{
  INT32  Chosen;
  UINTN  Index;

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    return;
  }

  for (Index = 0; mStaleChosenProps[Index] != NULL; Index++) {
    FdtDelProp (Fdt, Chosen, mStaleChosenProps[Index]);
  }
}

EFI_STATUS
EFIAPI
SunxiFdtPlatformDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID             *Fdt;
  SUNXI_BOOT_INFO  *Info;
  CONST CHAR8      *Model;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no device tree HOB\n", __func__));
    return EFI_NOT_FOUND;
  }

  FixupChosen (Fdt);

  Model = FdtGetProp (Fdt, 0, "model", NULL);
  Info  = SunxiGetBootInfoHob ();
  DEBUG ((
    DEBUG_INFO,
    "%a: model \"%a\", boot media %a\n",
    __func__,
    (Model != NULL) ? Model : "?",
    SunxiBootMediaName ((Info != NULL) ? Info->BootMedia : SunxiBootMediaUnknown)
    ));

  return gBS->InstallProtocolInterface (
                &ImageHandle,
                &gEdkiiPlatformHasDeviceTreeGuid,
                EFI_NATIVE_INTERFACE,
                NULL
                );
}
