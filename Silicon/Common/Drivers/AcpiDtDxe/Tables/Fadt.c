/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Psci.h"

EFI_STATUS
EFIAPI
GenerateFadt (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt;
  CONST ACPI_PSCI                            *Psci;
  Psci = Context->Psci;
  if (!Psci || !Psci->Found) {
    DEBUG ((DEBUG_ERROR, "%a: the tree describes no PSCI\n", __func__));
    return EFI_UNSUPPORTED;
  }
  if (!(Fadt = AllocateZeroPool (sizeof (*Fadt)))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    &Fadt->Header,
    EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE,
    sizeof (*Fadt),
    EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE_REVISION,
    ACPI_CREATOR_ID_EDK2
  );
  Fadt->PreferredPmProfile = EFI_ACPI_6_5_PM_PROFILE_TABLET;
  Fadt->Flags = EFI_ACPI_6_5_HW_REDUCED_ACPI | EFI_ACPI_6_5_LOW_POWER_S0_IDLE_CAPABLE;
  Fadt->ArmBootArch = EFI_ACPI_6_5_ARM_PSCI_COMPLIANT;
  if (Psci->UseHvc) Fadt->ArmBootArch |= EFI_ACPI_6_5_ARM_PSCI_USE_HVC;
  Fadt->MinorVersion = 0;
  *Table = &Fadt->Header;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
GenerateFacs (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_6_5_FIRMWARE_ACPI_CONTROL_STRUCTURE  *Facs;
  if (!(Facs = AllocateZeroPool (sizeof (*Facs)))) return EFI_OUT_OF_RESOURCES;
  Facs->Signature = EFI_ACPI_6_5_FIRMWARE_ACPI_CONTROL_STRUCTURE_SIGNATURE;
  Facs->Length    = sizeof (*Facs);
  Facs->Version   = EFI_ACPI_6_5_FIRMWARE_ACPI_CONTROL_STRUCTURE_VERSION;
  *Table = (EFI_ACPI_DESCRIPTION_HEADER *)Facs;
  return EFI_SUCCESS;
}
