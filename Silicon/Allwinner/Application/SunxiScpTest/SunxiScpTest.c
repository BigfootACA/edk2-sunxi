/** @file
  Test tool for the vendor BL31's SCP start-up (SiP 0x8000FF10) and PSCI
  resets, which hang until the SCP runs.

  Usage: SunxiScpTest start | reset | off

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <IndustryStandard/ArmStdSmc.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/FdtLib.h>
#include <Protocol/ShellParameters.h>
#include <Guid/Fdt.h>

#define ARM_SVC_ARISC_STARTUP  0x8000FF10

STATIC
EFI_STATUS
ScpStart (
  VOID
  )
{
  VOID                  *Fdt;
  UINTN                 Size;
  EFI_PHYSICAL_ADDRESS  Copy;
  EFI_STATUS            Status;
  ARM_SMC_ARGS          Args;

  Status = EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt);
  if (EFI_ERROR (Status) || (Fdt == NULL) || (FdtCheckHeader (Fdt) != 0)) {
    Print (L"no device tree configuration table: %r\n", Status);
    return EFI_NOT_FOUND;
  }

  Size = FdtTotalSize (Fdt);
  Copy = MAX_UINT32;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, EFI_SIZE_TO_PAGES (Size), &Copy);
  if (EFI_ERROR (Status)) {
    Print (L"cannot allocate %u bytes below 4 GiB: %r\n", (UINT32)Size, Status);
    return Status;
  }

  CopyMem ((VOID *)(UINTN)Copy, Fdt, Size);
  Print (L"device tree %p (%u bytes) copied to 0x%lx\n", Fdt, (UINT32)Size, Copy);
  Print (L"ARM_SVC_ARISC_STARTUP...\n");
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = ARM_SVC_ARISC_STARTUP;
  Args.Arg1 = (UINTN)Copy;
  ArmCallSmc (&Args);
  Print (L"ARM_SVC_ARISC_STARTUP returned 0x%lx\n", (UINT64)Args.Arg0);
  return EFI_SUCCESS;
}

STATIC
VOID
PsciCall (
  IN UINTN  Function
  )
{
  ARM_SMC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = Function;
  ArmCallSmc (&Args);
  Print (L"PSCI 0x%x returned 0x%lx\n", (UINT32)Function, (UINT64)Args.Arg0);
}

EFI_STATUS
EFIAPI
SunxiScpTestEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SHELL_PARAMETERS_PROTOCOL  *Parameters;
  EFI_STATUS                     Status;
  CONST CHAR16                   *Command;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiShellParametersProtocolGuid, (VOID **)&Parameters);
  if (EFI_ERROR (Status) || (Parameters->Argc != 2)) {
    Print (L"usage: SunxiScpTest start | reset | off\n");
    return EFI_INVALID_PARAMETER;
  }

  Command = Parameters->Argv[1];
  if (StrCmp (Command, L"start") == 0) {
    return ScpStart ();
  }

  if (StrCmp (Command, L"reset") == 0) {
    PsciCall (ARM_SMC_ID_PSCI_SYSTEM_RESET);
    return EFI_DEVICE_ERROR;
  }

  if (StrCmp (Command, L"off") == 0) {
    PsciCall (ARM_SMC_ID_PSCI_SYSTEM_OFF);
    return EFI_DEVICE_ERROR;
  }

  Print (L"usage: SunxiScpTest start | reset | off\n");
  return EFI_INVALID_PARAMETER;
}
