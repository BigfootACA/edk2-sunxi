/** @file
  OS supplicant device for the fTPM NV raw area: \_SB.TEE0 (RADXA040).

  The node is "edk2-sunxi,optee-rawfs" (firmware only); what the OS needs
  comes from gOpteeRawFsAreaProtocolGuid, which OpteeSupplicantLib installs
  once the UEFI supplicant has the area mounted and the fTPM TA session
  open, so a device is published only for an area that works:

    _DSD  "shm-base", "shm-size"    OP-TEE static SHM for the OS supplicant
                                    (the fTPM CRB window excluded)
          "rawfs-disk-guid"         "{GPT DiskGUID}" of the device holding it
          "rawfs-offset", "rawfs-size"  bytes, 4 KiB aligned

  No resources: the SHM is reserved memory, the driver checks it against
  OPTEE_SMC_GET_SHM_CONFIG and maps it itself.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AcpiDt.h"
#include "Dsdt.h"
#include "Sunxi.h"
#include <Library/FdtHelperLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/OpteeRawFsArea.h>

#define RAWFS_HID   "RADXA040"
#define RAWFS_NAME  "TEE0"

STATIC CONST CHAR8 *CONST  mRawFsCompatible[] = {
  "edk2-sunxi,optee-rawfs",
  NULL
};

STATIC
VOID
RawFsAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  OPTEE_RAWFS_AREA_PROTOCOL  *Area;
  AML_BUFFER                 Device, Extra;
  UINTN                      Count;
  CHAR8                      Guid[40];

  if ((Index != 0) || !FdtHelperIsAvailable (Context->Fdt, Node)) {
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gOpteeRawFsAreaProtocolGuid, NULL, (VOID **)&Area)) ||
      (Area->Revision < OPTEE_RAWFS_AREA_REVISION))
  {
    DEBUG ((DEBUG_INFO, "%a: fTPM NV supplicant not running; %a not published\n", __func__, RAWFS_NAME));
    return;
  }

  AsciiSPrint (Guid, sizeof (Guid), "{%g}", &Area->DiskGuid);

  Count = 0;
  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Context->Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "shm-base", Area->ShmBase);
  SunxiDsdAddInteger (&Extra, &Count, "shm-size", Area->ShmSize);
  SunxiDsdAddString (&Extra, &Count, "rawfs-disk-guid", Guid);
  SunxiDsdAddInteger (&Extra, &Count, "rawfs-offset", Area->Offset);
  SunxiDsdAddInteger (&Extra, &Count, "rawfs-size", Area->Size);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", RAWFS_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  SunxiAddDeviceProperties (&Device, NULL, &Extra, Count);
  AmlGenDevice (Scope, RAWFS_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, RAWFS_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a, disk %a area 0x%lx+0x%lx, SHM 0x%lx+0x%lx\n", __func__, RAWFS_NAME,
    RAWFS_HID, Guid, Area->Offset, Area->Size, Area->ShmBase, Area->ShmSize));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
}

CONST ACPI_DRIVER  gAcpiDriverOpteeRawFs = {
  .Name       = "OP-TEE fTPM NV",
  .Compatible = mRawFsCompatible,
  .Add        = RawFsAdd
};
