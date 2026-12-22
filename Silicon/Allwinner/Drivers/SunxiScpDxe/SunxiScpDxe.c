/** @file
  Start the SCP through the vendor BL31 at ExitBootServices (SiP
  0x8000FF10, x1 = a device tree below 4 GiB), as vendor u-boot does
  before the kernel. BL31 completes PSCI SYSTEM_RESET / SYSTEM_OFF through
  the SCP, so without this Windows hangs on reset.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Guid/Fdt.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#define ARM_SVC_ARISC_STARTUP  0x8000FF10

//
// Room for what is added to the tree after this driver has run.
//
#define SCP_FDT_SLACK  SIZE_64KB

STATIC EFI_PHYSICAL_ADDRESS  mScpFdt;
STATIC UINTN                 mScpFdtSize;
STATIC BOOLEAN               mScpStarted;
STATIC EFI_EVENT             mExitBootServicesEvent;

STATIC
VOID
EFIAPI
SunxiScpStart (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VOID          *Fdt;
  UINTN         Size;
  ARM_SMC_ARGS  Args;

  if (mScpStarted) {
    return;
  }

  mScpStarted = TRUE;
  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt)) ||
      (Fdt == NULL) || (FdtCheckHeader (Fdt) != 0))
  {
    Fdt = FdtHelperGetHobFdt ();
  }

  if ((Fdt == NULL) || (FdtCheckHeader (Fdt) != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: no device tree; the SCP is not started\n", __func__));
    return;
  }

  Size = FdtTotalSize (Fdt);
  if (Size > mScpFdtSize) {
    DEBUG ((DEBUG_ERROR, "%a: device tree (%u bytes) exceeds the %u reserved; the SCP is not started\n", __func__, (UINT32)Size, (UINT32)mScpFdtSize));
    return;
  }

  CopyMem ((VOID *)(UINTN)mScpFdt, Fdt, Size);
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = ARM_SVC_ARISC_STARTUP;
  Args.Arg1 = (UINTN)mScpFdt;
  ArmCallSmc (&Args);
  DEBUG ((DEBUG_INFO, "%a: SCP started with the device tree at 0x%lx: 0x%lx\n", __func__, mScpFdt, (UINT64)Args.Arg0));
}

EFI_STATUS
EFIAPI
SunxiScpDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no device tree HOB\n", __func__));
    return EFI_NOT_FOUND;
  }

  mScpFdtSize = ALIGN_VALUE (FdtTotalSize (Fdt) + SCP_FDT_SLACK, EFI_PAGE_SIZE);
  mScpFdt     = MAX_UINT32;
  Status      = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, EFI_SIZE_TO_PAGES (mScpFdtSize), &mScpFdt);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: cannot reserve %u bytes below 4 GiB: %r\n", __func__, (UINT32)mScpFdtSize, Status));
    return Status;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  SunxiScpStart,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &mExitBootServicesEvent
                  );
  if (EFI_ERROR (Status)) {
    gBS->FreePages (mScpFdt, EFI_SIZE_TO_PAGES (mScpFdtSize));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "%a: device tree for the SCP reserved at 0x%lx (%u bytes)\n", __func__, mScpFdt, (UINT32)mScpFdtSize));
  return EFI_SUCCESS;
}
