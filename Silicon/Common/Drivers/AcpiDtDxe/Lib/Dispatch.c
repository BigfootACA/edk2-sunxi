/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AcpiDt.h"

STATIC
CONST ACPI_DRIVER *
DispatchDriverFor (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST ACPI_DRIVER *Driver;
  UINTN Index, Which;
  for (Index = 0; Index < gAcpiDriverCount; Index++) {
    Driver = gAcpiDrivers[Index];
    if (!Driver->Compatible) continue;
    for (Which = 0; Driver->Compatible[Which]; Which++)
      if (AcpiDtCompatibleContains (Fdt, Node, Driver->Compatible[Which])) return Driver;
  }
  return NULL;
}

VOID
AcpiRunDrivers (
  IN OUT ACPI_CONTEXT  *Context
  )
{
  CONST ACPI_DRIVER *Driver;
  UINTN Claimed[ACPI_DRIVER_MAX];
  UINTN Index;
  INT32 Node;
  AML_BUFFER *Devices = Context->Devices;
  if (gAcpiDriverCount > ACPI_DRIVER_MAX) {
    DEBUG ((DEBUG_ERROR, "%a: %u drivers, but only %u fit; nothing dispatched\n", __func__, (UINT32)gAcpiDriverCount, (UINT32)ACPI_DRIVER_MAX));
    return;
  }
  for (Index = 0; Index < gAcpiDriverCount; Index++) {
    Claimed[Index] = 0;
    if (gAcpiDrivers[Index]->Begin) gAcpiDrivers[Index]->Begin (Devices, Context);
  }
  for (Node = fdt_next_node (Context->Fdt, -1, NULL); Node >= 0; Node = fdt_next_node (Context->Fdt, Node, NULL)) {
    Driver = DispatchDriverFor (Context->Fdt, Node);
    if (!Driver) continue;
    if (!AcpiDtIsEnabled (Context->Fdt, Node)) continue;
    for (Index = 0; gAcpiDrivers[Index] != Driver; Index++) {
    }
    if (Driver->Add) Driver->Add (Devices, Context, Node, Claimed[Index]);
    Claimed[Index]++;
  }
  for (Index = 0; Index < gAcpiDriverCount; Index++)
    if (gAcpiDrivers[Index]->End) gAcpiDrivers[Index]->End (Devices, Context, Claimed[Index]);
}

BOOLEAN
DsdtDeviceName (
  OUT CHAR8        *Name,
  IN  CONST CHAR8  *Prefix,
  IN  CONST CHAR8  *Short,
  IN  UINTN        Index
  )
{
  if (Index > 99) return FALSE;
  if (Index < 10) {
    Name[0] = Prefix[0];
    Name[1] = Prefix[1];
    Name[2] = Prefix[2];
    Name[3] = (CHAR8)('0' + Index);
  } else {
    Name[0] = Short[0];
    Name[1] = Short[1];
    Name[2] = (CHAR8)('0' + (Index / 10));
    Name[3] = (CHAR8)('0' + (Index % 10));
  }
  Name[4] = '\0';
  return TRUE;
}
