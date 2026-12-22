/** @file
  SMBIOS from the device tree.

  The driver generates the system's structures (SmbiosDtGenerate), then
  applies the board device tree's /smbios node (SmbiosDtBuild). The result
  is installed through EFI_SMBIOS_PROTOCOL with its handles kept; SmbiosDxe
  adds the end-of-table structure itself.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <IndustryStandard/SmBios.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/Smbios.h>

#include "SmbiosDt.h"

/**
  Hand every structure but the terminator to SmbiosDxe.
**/
STATIC
EFI_STATUS
Install (
  IN EFI_SMBIOS_PROTOCOL  *Smbios,
  IN UINT8                *Data,
  IN UINTN                Size
  )
{
  EFI_SMBIOS_TABLE_HEADER  *Header;
  EFI_SMBIOS_HANDLE        Handle;
  UINTN                    At;
  UINTN                    Count;
  EFI_STATUS               Status;

  Count = 0;
  for (At = 0; At < Size;) {
    Header = (EFI_SMBIOS_TABLE_HEADER *)(Data + At);
    //
    // Validated: the formatted part is followed by strings and a double
    // NUL.
    //
    for (At += Header->Length; Data[At] != 0 || Data[At + 1] != 0; At++) {
    }

    At += 2;
    if (Header->Type == SMBIOS_TYPE_END_OF_TABLE) {
      break;
    }

    Handle = Header->Handle;
    Status = Smbios->Add (Smbios, NULL, &Handle, Header);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "SmbiosDt: adding type %u handle 0x%x: %r\n", Header->Type, Header->Handle, Status));
      return Status;
    }

    Count++;
  }

  DEBUG ((DEBUG_INFO, "SmbiosDt: installed %u structures (%u bytes)\n", Count, Size));
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SmbiosDtDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SMBIOS_PROTOCOL  *Smbios;
  CONST VOID           *Fdt;
  UINT8                *Baseline;
  UINT8                *Data;
  UINTN                BaselineSize;
  UINTN                DataSize;
  UINT8                Version[3];
  EFI_STATUS           Status;

  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_WARN, "SmbiosDt: no device tree, generating from the CPU only\n"));
  }

  Status = SmbiosDtGenerate (Fdt, &Baseline, &BaselineSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SmbiosDt: generating: %r\n", Status));
    return Status;
  }

  Status = (Fdt != NULL) ? SmbiosDtBuild (Fdt, Baseline, BaselineSize, &Data, &DataSize, Version) : EFI_NOT_FOUND;
  if (!EFI_ERROR (Status)) {
    if ((Version[0] > Smbios->MajorVersion) ||
        ((Version[0] == Smbios->MajorVersion) && (Version[1] > Smbios->MinorVersion)))
    {
      DEBUG ((
        DEBUG_WARN,
        "SmbiosDt: /smbios is SMBIOS %u.%u, the entry point says %u.%u\n",
        Version[0],
        Version[1],
        Smbios->MajorVersion,
        Smbios->MinorVersion
        ));
    }
  } else {
    //
    // A broken /smbios must not cost the system its tables.
    //
    if (Status != EFI_NOT_FOUND) {
      DEBUG ((DEBUG_ERROR, "SmbiosDt: /smbios: %r, using the generated tables\n", Status));
    }

    Data     = Baseline;
    DataSize = BaselineSize;
    Status   = SmbiosDtValidate (Baseline, BaselineSize);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "SmbiosDt: generated table is invalid\n"));
      FreePool (Baseline);
      return Status;
    }
  }

  Status = Install (Smbios, Data, DataSize);
  if (Data != Baseline) {
    FreePool (Data);
  }

  FreePool (Baseline);
  return Status;
}
