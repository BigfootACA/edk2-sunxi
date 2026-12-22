/** @file
  A733 IR receiver (\_SB.IRRn, RADXA610) for sunxi_infrared_remote.

  The driver has no clock or pin control and assumes a 3 MHz module clock:
  firmware applies the "default" pinctrl, releases the reset and runs the
  clock at 24 MHz / 8.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define IR_HID               "RADXA610"
#define IR_MIN_SIZE          0x40
#define S_IRRX_BASE          0x07040000
#define IR_MODULE_HZ         3000000

#define R_CCU_S_IRRX_CLK     0x01C0
#define R_CCU_S_IRRX_BGR     0x01CC
#define S_IRRX_CLK_3MHZ      (BIT31 | (2U << 24) | 7U)    // SYS_CLK24M / 8

STATIC
EFI_STATUS
IrEnable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32       RCcu;
  UINT64      Base, Size;
  EFI_STATUS  Status;

  RCcu = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,sun60iw2-r-ccu");
  if ((RCcu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, RCcu, 0, &Base, &Size)) || (Size < R_CCU_S_IRRX_BGR + 4)) {
    DEBUG ((DEBUG_ERROR, "%a: R_CCU registers not found\n", __func__));
    return EFI_NOT_FOUND;
  }

  Status = FdtDeviceSetPinctrlState (Fdt, Node, "default");
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: pinctrl default: %r\n", __func__, Status));
    return Status;
  }

  // Reset released, bus gate, then the module clock (rate before gate).
  MmioOr32 ((UINTN)Base + R_CCU_S_IRRX_BGR, BIT16);
  MmioOr32 ((UINTN)Base + R_CCU_S_IRRX_BGR, BIT0);
  MmioWrite32 ((UINTN)Base + R_CCU_S_IRRX_CLK, S_IRRX_CLK_3MHZ & ~(UINT32)BIT31);
  MmioWrite32 ((UINTN)Base + R_CCU_S_IRRX_CLK, S_IRRX_CLK_3MHZ);
  DEBUG ((DEBUG_INFO, "%a: S_IRRX CLK %08x BGR %08x\n", __func__,
    MmioRead32 ((UINTN)Base + R_CCU_S_IRRX_CLK), MmioRead32 ((UINTN)Base + R_CCU_S_IRRX_BGR)));
  return ((MmioRead32 ((UINTN)Base + R_CCU_S_IRRX_BGR) & (BIT16 | BIT0)) == (BIT16 | BIT0)) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
VOID
IrAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size;
  UINTN       Count = 0;
  CHAR8       Name[5];

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < IR_MIN_SIZE) || ((Base + Size) > MAX_UINT32)) {
    DEBUG ((DEBUG_ERROR, "%a: %a reg unusable; not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (Base != S_IRRX_BASE) {
    DEBUG ((DEBUG_WARN, "%a: %a is not S_IRRX; its clocks are not handled, not published\n", __func__,
      fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: IR interrupt cannot be described; not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  if (EFI_ERROR (IrEnable (Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: %a not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "clock-frequency", IR_MODULE_HZ);

  AsciiSPrint (Name, sizeof (Name), "IRR%u", (UINT32)Index);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", IR_HID);
  AmlGenNameInteger (&Device, "_UID", Index);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx\n", __func__, Name, IR_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mIrCompatible[] = {
  "allwinner,irrx",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiIrRx = {
  .Name       = "sunxi IR receiver",
  .Compatible = mIrCompatible,
  .Add        = IrAdd
};
