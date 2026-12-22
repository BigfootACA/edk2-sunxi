/** @file
  Arm CoreLink Power Policy Unit (PPU, as found in the PCK-600 power
  control kit): power policy requests and status.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef ARM_PPU_LIB_H_
#define ARM_PPU_LIB_H_

#include <Uefi/UefiBaseType.h>

#define ARM_PPU_PWPR  0x000          // power policy
#define ARM_PPU_PWSR  0x008          // power status
#define ARM_PPU_POWER_MODE_MASK  0xF

#define ARM_PPU_MODE_OFF  0x0
#define ARM_PPU_MODE_ON   0x8

/**
  @return Current power mode (PWSR[3:0]) of the PPU at Base.
**/
UINT32
EFIAPI
ArmPpuGetPowerMode (
  IN UINTN  Base
  );

/**
  Request Mode through PWPR and wait until PWSR reports it.

  @retval EFI_SUCCESS   The domain is in Mode.
  @retval EFI_TIMEOUT   It did not get there within TimeoutUs.
**/
EFI_STATUS
EFIAPI
ArmPpuSetPowerMode (
  IN UINTN   Base,
  IN UINT32  Mode,
  IN UINTN   TimeoutUs
  );

#endif // ARM_PPU_LIB_H_
