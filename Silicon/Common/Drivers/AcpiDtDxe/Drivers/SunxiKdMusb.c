/** @file
  Inventra USB OTG (USB0) as a KDNET port for kd_8003_1f3a.dll: \_SB.UDCn
  (RADXA300) and DBG2 0x8003 / 0x1F3A. Only for nodes with
  "allwinner,kdnet-debug".

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"

#define DBG2_PORT_TYPE_VENDOR   0x8003
#define DBG2_PORT_SUBTYPE_MUSB  0x1F3A        // Allwinner USB vendor ID: kd_8003_1f3a.dll

#define KD_MUSB_MAX  2
#define KD_MUSB_HID  "RADXA300"

STATIC INT32  mKdMusbNodes[KD_MUSB_MAX];
STATIC UINTN  mKdMusbCount;

STATIC
VOID
KdMusbBegin (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  mKdMusbCount = 0;
}

STATIC
VOID
KdMusbAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources;
  CHAR8       Name[5];

  if (fdt_getprop (Context->Fdt, Node, "allwinner,kdnet-debug", NULL) == NULL) {
    return;
  }

  if ((mKdMusbCount >= KD_MUSB_MAX) || !DsdtDeviceName (Name, "UDC", "UD", mKdMusbCount)) {
    DEBUG ((DEBUG_WARN, "%a: %a: no room; not a debug port\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Context->Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Context->Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a lacks reg or interrupts; not published\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", KD_MUSB_HID);
  AmlGenNameInteger (&Device, "_UID", 0x10 + mKdMusbCount);
  DsdtAddCoherency (&Device, Context->Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddTreePath (&Device, Context->Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);

  mKdMusbNodes[mKdMusbCount++] = Node;
}

STATIC
VOID
KdMusbEnd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     UINTN               Count
  )
{
  DBG2_PORT  Port;
  UINT64     Base, Size;
  UINTN      Index;

  if (!Context->Dbg2) {
    return;
  }

  for (Index = 0; Index < mKdMusbCount; Index++) {
    if (EFI_ERROR (AcpiDtGetReg (Context->Fdt, mKdMusbNodes[Index], 0, &Base, &Size)) || (Size > MAX_UINT32)) {
      continue;
    }

    ZeroMem (&Port, sizeof (Port));
    Port.Type        = DBG2_PORT_TYPE_VENDOR;
    Port.Subtype     = DBG2_PORT_SUBTYPE_MUSB;
    Port.WindowCount = 1;
    Port.Base[0]     = Base;
    Port.Size[0]     = (UINT32)Size;
    Port.Name        = AcpiNamespaceLookup (Context->Namespace, mKdMusbNodes[Index]);
    if (Port.Name == NULL) {
      Port.Name = DBG2_NO_NAMESPACE_OBJECT;
    }

    AcpiDbg2Record (Context->Dbg2, &Port);
    DEBUG ((DEBUG_INFO, "%a: %a at 0x%lx+0x%lx is a KDNET MUSB port (DBG2 0x8003/0x1F3A)\n", __func__, fdt_get_name (Context->Fdt, mKdMusbNodes[Index], NULL), Base, Size));
  }
}

STATIC CONST CHAR8 *CONST  mKdMusbCompatible[] = {
  "allwinner,sunxi-udc",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiKdMusb = {
  .Name       = "Allwinner MUSB debug",
  .Compatible = mKdMusbCompatible,
  .Begin      = KdMusbBegin,
  .Add        = KdMusbAdd,
  .End        = KdMusbEnd
};
