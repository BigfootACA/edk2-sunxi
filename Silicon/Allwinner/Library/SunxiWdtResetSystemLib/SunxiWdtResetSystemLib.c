/** @file
  ResetSystemLib for Allwinner SoCs: cold/warm reset through the SoC
  watchdog, shutdown through PSCI.

  The vendor BL31 shipped with BOOT0 hangs on PSCI SYSTEM_RESET when it is
  not paired with the SCP firmware the way BOOT0 sets it up, so the reset
  is done here by writing the watchdog's software-reset register. The
  watchdog is located through the device tree (gFdtHobGuid); the register
  layout is picked from a table keyed by compatible string. The MMIO page
  is registered as a runtime region so the OS can still reset through
  EFI ResetSystem() after SetVirtualAddressMap().

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <IndustryStandard/ArmStdSmc.h>
#include <Library/ArmMonitorLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/ResetSystemLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>

typedef struct {
  CONST CHAR8    *Compatible;
  UINT32         SoftResetOffset;   // register that resets the system at once
  UINT32         SoftResetValue;    // key | enable
  UINT32         ModeOffset;        // watchdog mode register (disabled first)
  UINT32         ModeDisableValue;
} SUNXI_WDT_VARIANT;

//
// A733 UM 8.3.6 (WDT v103): WDT_SRST_REG 0x08, WDT_MODE_REG 0x14, both
// with KEY_FIELD 0x16AA in bits 31:16. The UM requires the watchdog to be
// disabled when the software reset is used.
//
STATIC CONST SUNXI_WDT_VARIANT  mVariants[] = {
  { "allwinner,wdt-v103", 0x08, 0x16AA0001, 0x14, 0x16AA0000 },
};

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,wdt-v103",
  NULL
};

STATIC UINTN                    mWdtBase;
STATIC CONST SUNXI_WDT_VARIANT  *mVariant;
STATIC EFI_EVENT                mVirtualAddressChangeEvent;

//
// /chosen "edk2,shutdown-resets": EFI ResetSystem (EfiResetShutdown) resets
// instead of PSCI SYSTEM_OFF. For a bench board without a power switch in
// reach: a pre-OS shutdown (e.g. Enter on the Windows Boot Manager error
// page) then lands back in FEL (RTC FEL flag) or in the boot media, not in
// a dead board. The OS's own shutdown calls PSCI directly and is unchanged.
//
STATIC BOOLEAN                  mShutdownResets;

STATIC
VOID
EFIAPI
SunxiWdtVirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, (VOID **)&mWdtBase);
}

/**
  Find the watchdog in the device tree and register its MMIO page for
  runtime use.
**/
EFI_STATUS
EFIAPI
SunxiWdtResetSystemLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  INT32       Node;
  UINTN       Index;
  UINT64      Base;
  UINT64      Size;
  UINT64      PageBase;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no device tree; reset falls back to PSCI\n", __func__));
    return EFI_SUCCESS;
  }

  Node = FdtPathOffset (Fdt, "/chosen");
  if ((Node >= 0) && (FdtGetProp (Fdt, Node, "edk2,shutdown-resets", NULL) != NULL)) {
    mShutdownResets = TRUE;
    DEBUG ((DEBUG_INFO, "%a: shutdown resets (edk2,shutdown-resets)\n", __func__));
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, &Index);
  if (Node < 0) {
    DEBUG ((DEBUG_ERROR, "%a: no supported watchdog; reset falls back to PSCI\n", __func__));
    return EFI_SUCCESS;
  }

  Status = FdtHelperGetReg (Fdt, Node, 0, &Base, &Size);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: watchdog has no usable reg: %r\n", __func__, Status));
    return EFI_SUCCESS;
  }

  PageBase = Base & ~(UINT64)EFI_PAGE_MASK;
  Status   = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    PageBase,
                    EFI_PAGE_SIZE,
                    EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                    );
  if (EFI_ERROR (Status) && (Status != EFI_ACCESS_DENIED)) {
    DEBUG ((DEBUG_ERROR, "%a: AddMemorySpace (0x%lx): %r\n", __func__, PageBase, Status));
    return EFI_SUCCESS;
  }

  Status = gDS->SetMemorySpaceAttributes (
                  PageBase,
                  EFI_PAGE_SIZE,
                  EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: SetMemorySpaceAttributes (0x%lx): %r\n", __func__, PageBase, Status));
    return EFI_SUCCESS;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  SunxiWdtVirtualAddressChange,
                  NULL,
                  &gEfiEventVirtualAddressChangeGuid,
                  &mVirtualAddressChangeEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: CreateEventEx: %r\n", __func__, Status));
    return EFI_SUCCESS;
  }

  mWdtBase = (UINTN)Base;
  mVariant = &mVariants[Index];
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx\n", __func__, mVariant->Compatible, Base));
  return EFI_SUCCESS;
}

STATIC
VOID
SunxiWdtReset (
  VOID
  )
{
  ARM_MONITOR_ARGS  Args;

  if (mVariant != NULL) {
    MmioWrite32 (mWdtBase + mVariant->ModeOffset, mVariant->ModeDisableValue);
    MmioWrite32 (mWdtBase + mVariant->SoftResetOffset, mVariant->SoftResetValue);
    CpuDeadLoop ();
  }

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = ARM_SMC_ID_PSCI_SYSTEM_RESET;
  ArmMonitorCall (&Args);
}

/**
  This function causes a system-wide reset (cold reset).
**/
VOID
EFIAPI
ResetCold (
  VOID
  )
{
  SunxiWdtReset ();
}

/**
  This function causes a system-wide initialization (warm reset). The
  watchdog resets the whole SoC, so this is a cold reset as well.
**/
VOID
EFIAPI
ResetWarm (
  VOID
  )
{
  SunxiWdtReset ();
}

/**
  This function causes the system to enter a power state equivalent to the
  ACPI G2/S5 or G3 states. Done through PSCI SYSTEM_OFF; returns if the
  monitor does not support it. With /chosen "edk2,shutdown-resets" it is a
  cold reset instead.
**/
VOID
EFIAPI
ResetShutdown (
  VOID
  )
{
  ARM_MONITOR_ARGS  Args;

  if (mShutdownResets) {
    SunxiWdtReset ();
  }

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = ARM_SMC_ID_PSCI_SYSTEM_OFF;
  ArmMonitorCall (&Args);
}

/**
  Platform-specific reset: treated as a cold reset.
**/
VOID
EFIAPI
ResetPlatformSpecific (
  IN UINTN  DataSize,
  IN VOID   *ResetData
  )
{
  ResetCold ();
}

/**
  The ResetSystem function resets the entire platform.
**/
VOID
EFIAPI
ResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  switch (ResetType) {
    case EfiResetWarm:
      ResetWarm ();
      break;

    case EfiResetCold:
      ResetCold ();
      break;

    case EfiResetShutdown:
      ResetShutdown ();
      return;

    case EfiResetPlatformSpecific:
      ResetPlatformSpecific (DataSize, ResetData);
      return;

    default:
      return;
  }
}
