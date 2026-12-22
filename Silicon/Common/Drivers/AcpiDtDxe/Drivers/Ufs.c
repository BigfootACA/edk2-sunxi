/** @file
  UFS host controllers for sunxi_dw_ufs. The device deliberately matches
  no storufs.sys ID (no QCOM24A5 _CID, no _CLS): storufs assumes coherent
  DMA and bugchecks 0x1D5 here. The link stays up at ExitBootServices; the
  child at _ADR 8 is the boot disk.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"

#define UFS_DEVICE_NAME     "DEV0"
#define UFS_DEVICE_ADDRESS  0x08
#define UFS_STA_PRESENT     0x0F

STATIC CONST struct {
  CONST CHAR8    *Compatible;
  CONST CHAR8    *Hid;
} mUfsKinds[] = {
  { "allwinner,sunxi-ufs-v0", "RADXA200" },
  { "jedec,ufs-2.0",          "RADXA200" },
};

STATIC
CONST CHAR8 *
UfsHid (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINTN Index;

  for (Index = 0; Index < ARRAY_SIZE (mUfsKinds); Index++) {
    if (AcpiDtCompatibleContains (Fdt, Node, mUfsKinds[Index].Compatible)) {
      return mUfsKinds[Index].Hid;
    }
  }

  return NULL;
}

STATIC
VOID
UfsAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Embedded, Resources;
  CHAR8 Name[5];
  CONST CHAR8 *Hid = UfsHid (Context->Fdt, Node);

  if (!Hid) return;
  if (!DsdtDeviceName (Name, "UFS", "UF", Index)) return;
  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisterSpan (&Resources, Context->Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Context->Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a cannot be described; not published\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Embedded);
  AmlGenNameInteger (&Embedded, "_ADR", UFS_DEVICE_ADDRESS);
  AmlGenNameInteger (&Embedded, "_RMV", 0);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", Hid);
  AmlGenNameInteger (&Device, "_UID", Index);
  DsdtAddCoherency (&Device, Context->Fdt, Node);
  AmlGenNameInteger (&Device, "_STA", UFS_STA_PRESENT);
  AmlGenCurrentResources (&Device, &Resources);
  AmlGenDevice (&Device, UFS_DEVICE_NAME, &Embedded);
  DsdtAddTreePath (&Device, Context->Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a)\n", __func__, Name, Hid, fdt_get_name (Context->Fdt, Node, NULL)));
  AmlBufferFree (&Device);
  AmlBufferFree (&Embedded);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mUfsCompatible[] = {
  "allwinner,sunxi-ufs-v0",
  "jedec,ufs-2.0",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverUfs = {
  .Name       = "UFS",
  .Compatible = mUfsCompatible,
  .Add        = UfsAdd
};
