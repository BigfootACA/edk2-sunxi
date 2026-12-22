/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "Dsdt.h"

#define DSDT_COMPLIANCE_REVISION  2

EFI_STATUS
EFIAPI
GenerateDsdt (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_DESCRIPTION_HEADER *Dsdt;
  AML_BUFFER Body;
  EFI_STATUS Status;
  UINTN Length;
  if (!Context->Devices) return EFI_UNSUPPORTED;
  if (EFI_ERROR (Context->Devices->Status)) return Context->Devices->Status;
  AmlBufferInit (&Body);
  AmlGenScope (&Body, DSDT_SYSTEM_BUS, Context->Devices);
  if (EFI_ERROR (Body.Status)) {
    Status = Body.Status;
    goto Done;
  }
  Length = sizeof (*Dsdt) + Body.Size;
  if (!(Dsdt = AllocateZeroPool (Length))) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }
  AcpiInitHeader (
    Dsdt,
    EFI_ACPI_6_5_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE,
    (UINT32)Length,
    DSDT_COMPLIANCE_REVISION,
    ACPI_CREATOR_ID_INTL
  );
  CopyMem (Dsdt + 1, Body.Data, Body.Size);
  DEBUG ((DEBUG_INFO, "%a: %u bytes of namespace\n", __func__, (UINT32)Length));
  *Table = Dsdt;
  Status = EFI_SUCCESS;
Done:
  AmlBufferFree (&Body);
  return Status;
}
