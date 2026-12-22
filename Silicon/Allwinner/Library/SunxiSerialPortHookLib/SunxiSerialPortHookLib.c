/** @file
  PlatformHookLib for MdeModulePkg's BaseSerialPortLib16550 (the 16550 "IP
  core") describing the Allwinner UART variant.

  The UART base address (and clock, if the node has "clock-frequency") come
  from the console node of the firmware device tree embedded in the FD,
  which is reachable from the first instruction on, so the same instance
  serves SEC and DXE. Register stride / access width are properties of the
  Allwinner variant and are fixed per SoC family in the DSC.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Base.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/PcdLib.h>
#include <Library/PlatformHookLib.h>
#include <Library/SunxiBootInfoLib.h>

//
// UART variants handled by this hook. All of them are 8250/16550 cores with
// 32-bit registers at a 4-byte stride (reg-shift = 2, reg-io-width = 4).
//
STATIC CONST CHAR8 *CONST  mSunxiUartCompat[] = {
  "allwinner,uart-v100",          // vendor BSP binding
  "allwinner,sun50i-a64-uart",    // mainline-style bindings
  "snps,dw-apb-uart",
  NULL
};

RETURN_STATUS
EFIAPI
PlatformHookSerialPortInitialize (
  VOID
  )
{
  VOID           *Fdt;
  INT32          Node;
  CONST CHAR8    *Compat;
  INT32          CompatLen;
  UINTN          Index;
  UINT64         Base;
  UINT32         Value;
  RETURN_STATUS  Status;

  Fdt = SunxiGetFirmwareFdt ();
  if (Fdt == NULL) {
    // Keep the build-time fallback in PcdSerialRegisterBase.
    return RETURN_SUCCESS;
  }

  Node = FdtHelperGetStdoutNode (Fdt);
  if (Node < 0) {
    return RETURN_NOT_FOUND;
  }

  Compat = FdtGetProp (Fdt, Node, "compatible", &CompatLen);
  for (Index = 0; (Compat != NULL) && (mSunxiUartCompat[Index] != NULL); Index++) {
    if (FdtStringListContains (Compat, CompatLen, mSunxiUartCompat[Index]) != 0) {
      break;
    }
  }

  if ((Compat == NULL) || (mSunxiUartCompat[Index] == NULL)) {
    // Unknown variant: the register layout below may not apply.
    return RETURN_UNSUPPORTED;
  }

  Status = FdtHelperGetReg (Fdt, Node, 0, &Base, NULL);
  if (RETURN_ERROR (Status)) {
    return Status;
  }

  Status = PcdSet64S (PcdSerialRegisterBase, Base);
  if (RETURN_ERROR (Status)) {
    return Status;
  }

  if (!RETURN_ERROR (FdtHelperGetU32 (Fdt, Node, "clock-frequency", &Value)) && (Value != 0)) {
    Status = PcdSet32S (PcdSerialClockRate, Value);
  }

  //
  // Mainline-style nodes spell out the register layout; make sure it agrees
  // with the build-time variant configuration.
  //
  if (!RETURN_ERROR (FdtHelperGetU32 (Fdt, Node, "reg-shift", &Value))) {
    ASSERT ((1U << Value) == FixedPcdGet32 (PcdSerialRegisterStride));
  }

  return Status;
}
