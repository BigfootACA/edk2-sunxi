/** @file
  Delete the enrolled Secure Boot keys and return to setup mode.

  DeleteSecureBootVariables() switches to custom mode (allowed because
  PlatformSecureLib reports a physically present user), deletes dbt, dbx, db,
  KEK and PK, and switches back to standard mode. Without a PK the platform is
  in setup mode and SecureBoot reads 0 from the next boot.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>
#include <UefiSecureBoot.h>
#include <Library/SecureBootVariableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

STATIC
UINT8
ReadMode (
  IN CHAR16  *Name
  )
{
  UINT8  Value;
  UINTN  Size;

  Size = sizeof (Value);
  if (EFI_ERROR (gRT->GetVariable (Name, &gEfiGlobalVariableGuid, NULL, &Size, &Value))) {
    return 0xFF;
  }

  return Value;
}

EFI_STATUS
EFIAPI
SecureBootClearAppEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  Print (L"before: SetupMode=%d SecureBoot=%d\n", ReadMode (L"SetupMode"), ReadMode (L"SecureBoot"));
  Status = DeleteSecureBootVariables ();
  Print (L"DeleteSecureBootVariables: %r\n", Status);
  Print (L"after:  SetupMode=%d (SecureBoot follows at the next boot)\n", ReadMode (L"SetupMode"));
  return Status;
}
