/** @file
  A733 (sun60iw2) pin controller descriptions for SunxiPinctrlDxe.

  Register layout from the A733 User Manual (18.14 GPIO) and the vendor BSP
  (pinctrl-sunxi.c: SUNXI_PCTL_HW_TYPE_4/10 for "pio", TYPE_1 for "r_pio").
  Pin functions are generated from the BSP tables (A733PinFunctions.h).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/SunxiPinctrlDataLib.h>

#include "A733PinFunctions.h"

STATIC CONST SUNXI_PINCTRL_DESC  mDescriptors[] = {
  {
    "allwinner,sun60iw2-pinctrl",
    'A', 0x80, 0x80, 0x10, 0x20, 0x30,     // PB_CFG0 at 0x100 (UM 18.14.5)
    mPioFunctions, ARRAY_SIZE (mPioFunctions),
    'F', 0x70, 0x48                       // PF 1.8/3.3 V switch (BSP sunxi_pinctrl_hw_info TYPE_4/10)
  },
  {
    "allwinner,sun60iw2-r-pinctrl",
    'L', 0x00, 0x30, 0x10, 0x14, 0x24,
    mRPioFunctions, ARRAY_SIZE (mRPioFunctions),
    0, 0, 0
  },
};

CONST SUNXI_PINCTRL_DESC *
EFIAPI
SunxiPinctrlGetDescriptors (
  OUT UINTN  *Count
  )
{
  *Count = ARRAY_SIZE (mDescriptors);
  return mDescriptors;
}
