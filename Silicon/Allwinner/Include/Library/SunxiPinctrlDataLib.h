/** @file
  Per-SoC pin controller descriptions consumed by SunxiPinctrlDxe.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_PINCTRL_DATA_LIB_H_
#define SUNXI_PINCTRL_DATA_LIB_H_

#include <Uefi/UefiBaseType.h>

typedef struct {
  CHAR8          Bank;        // 'A'...
  UINT8          Pin;
  UINT8          Mux;
  CONST CHAR8    *Function;   // DT "function" name
} SUNXI_PIN_FUNCTION;

//
// Register layout of one controller (vendor BSP "sunxi_pinctrl_hw_info").
// Bank b (counted from FirstBank) lives at BankOffset + b * BankSize:
// CFG at +0 (4 bits/pin), DATA at +DataOffset (1 bit/pin),
// DRV at +DriveOffset (4 bits/pin), PULL at +PullOffset (2 bits/pin).
//
typedef struct {
  CONST CHAR8                 *Compatible;
  CHAR8                       FirstBank;
  UINT32                      BankOffset;
  UINT32                      BankSize;
  UINT32                      DataOffset;
  UINT32                      DriveOffset;
  UINT32                      PullOffset;
  CONST SUNXI_PIN_FUNCTION    *Functions;
  UINTN                       FunctionCount;
  //
  // IO voltage of a bank with an internal 1.8/3.3 V switch (SD on PF),
  // set through the DT "power-source" (mV) of a pin group. 0: none.
  // PowerCtrlReg: 1 = 3.3 V, 0 = 1.8 V. PowerValReg bit (bank * 2) shows the
  // level reached; its polarity differs between IC revisions, so only its
  // change is waited for (BSP sunxi_power_auto_switch_pf).
  //
  CHAR8                       PowerSourceBank;
  UINT32                      PowerCtrlReg;
  UINT32                      PowerValReg;
} SUNXI_PINCTRL_DESC;

CONST SUNXI_PINCTRL_DESC *
EFIAPI
SunxiPinctrlGetDescriptors (
  OUT UINTN  *Count
  );

#endif // SUNXI_PINCTRL_DATA_LIB_H_
