/** @file
  MCFG: one ECAM entry per PCI host bridge a driver recorded in
  Context->Pcie (Drivers/SunxiPcie.c). Base address is that of bus 0 of
  the segment, as the table defines it, even where the first bus is not 0.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "Pcie.h"
#include <IndustryStandard/MemoryMappedConfigurationSpaceAccessTable.h>

#pragma pack(1)
typedef struct {
  EFI_ACPI_MEMORY_MAPPED_CONFIGURATION_BASE_ADDRESS_TABLE_HEADER                     Header;
  EFI_ACPI_MEMORY_MAPPED_ENHANCED_CONFIGURATION_SPACE_BASE_ADDRESS_ALLOCATION_STRUCTURE  Entries[ACPI_PCIE_MAX];
} ACPI_MCFG;
#pragma pack()

EFI_STATUS
EFIAPI
GenerateMcfg (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  ACPI_MCFG         *Mcfg;
  CONST ACPI_PCIE   *Pcie = Context->Pcie;
  UINTN             Index;
  UINT32            Length;

  if (!Pcie || (Pcie->Count == 0)) return EFI_UNSUPPORTED;
  Length = (UINT32)(sizeof (Mcfg->Header) + Pcie->Count * sizeof (Mcfg->Entries[0]));
  if (!(Mcfg = AllocateZeroPool (sizeof (*Mcfg)))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    &Mcfg->Header.Header,
    EFI_ACPI_6_5_PCI_EXPRESS_MEMORY_MAPPED_CONFIGURATION_SPACE_BASE_ADDRESS_DESCRIPTION_TABLE_SIGNATURE,
    Length,
    EFI_ACPI_MEMORY_MAPPED_CONFIGURATION_SPACE_ACCESS_TABLE_REVISION,
    ACPI_CREATOR_ID_INTL
  );
  for (Index = 0; Index < Pcie->Count; Index++) {
    Mcfg->Entries[Index].BaseAddress           = Pcie->Entries[Index].EcamBase;
    Mcfg->Entries[Index].PciSegmentGroupNumber = (UINT16)Pcie->Entries[Index].Segment;
    Mcfg->Entries[Index].StartBusNumber        = (UINT8)Pcie->Entries[Index].FirstBus;
    Mcfg->Entries[Index].EndBusNumber          = (UINT8)Pcie->Entries[Index].LastBus;
  }
  *Table = &Mcfg->Header.Header;
  return EFI_SUCCESS;
}
