/** @file
  Arm CoreLink Power Policy Unit (PPU): power policy requests and status.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/ArmLib.h>
#include <Library/ArmPpuLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

UINT32
EFIAPI
ArmPpuGetPowerMode (
  IN UINTN  Base
  )
{
  return MmioRead32 (Base + ARM_PPU_PWSR) & ARM_PPU_POWER_MODE_MASK;
}

EFI_STATUS
EFIAPI
ArmPpuSetPowerMode (
  IN UINTN   Base,
  IN UINT32  Mode,
  IN UINTN   TimeoutUs
  )
{
  if (ArmPpuGetPowerMode (Base) == Mode) {
    return EFI_SUCCESS;
  }

  MmioWrite32 (
    Base + ARM_PPU_PWPR,
    (MmioRead32 (Base + ARM_PPU_PWPR) & ~ARM_PPU_POWER_MODE_MASK) | (Mode & ARM_PPU_POWER_MODE_MASK)
    );
  ArmDataSynchronizationBarrier ();

  while (ArmPpuGetPowerMode (Base) != Mode) {
    if (TimeoutUs-- == 0) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }

  return EFI_SUCCESS;
}
