/** @file
  Allwinner pin controllers as GPIO controller devices (\_SB.GPI0 main,
  \_SB.GPI1 R domain) for windows-sunxi's sunxi_gpio (GpioClx).

  _CRS: the register block, then one interrupt per interrupt-capable bank
  in DT order. _DSD "sunxi,irq-banks" gives the bank index (PA = 0, or
  PL = 0 on the R controller) of each interrupt, from the vendor kernel's
  irq_bank_map (radxa/allwinner-bsp 65cfe558). GpioIo / GpioInt pin
  numbers are controller-local: bank * 32 + pin.

  IDs and properties: windows-sunxi docs/acpi-interface.md.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "Sunxi.h"

#define GPIO_HID  "RADXA100"

STATIC CONST UINT8  mSun60iw2MainBanks[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };   // PB..PK
STATIC CONST UINT8  mSun60iw2RBanks[]    = { 0, 1 };                            // PL, PM

STATIC CONST struct {
  CONST CHAR8    *Compatible;
  CONST UINT8    *Banks;
  UINTN          BankCount;
} mGpioKinds[] = {
  { "allwinner,sun60iw2-pinctrl",   mSun60iw2MainBanks, ARRAY_SIZE (mSun60iw2MainBanks) },
  { "allwinner,sun60iw2-r-pinctrl", mSun60iw2RBanks,    ARRAY_SIZE (mSun60iw2RBanks)    },
};

STATIC
VOID
GpioAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra, Banks;
  CONST VOID *Fdt = Context->Fdt;
  CHAR8 Name[5];
  UINTN Kind, Bank, Count = 0, Interrupts;

  for (Kind = 0; Kind < ARRAY_SIZE (mGpioKinds); Kind++) {
    if (AcpiDtIsCompatible (Fdt, Node, mGpioKinds[Kind].Compatible)) break;
  }
  if (Kind == ARRAY_SIZE (mGpioKinds)) return;

  Interrupts = AcpiDtInterruptCount (Fdt, Node);
  if (Interrupts != mGpioKinds[Kind].BankCount) {
    DEBUG ((
      DEBUG_ERROR,
      "%a: %a has %u interrupts, the bank map %u; not published\n",
      __func__, fdt_get_name (Fdt, Node, NULL), (UINT32)Interrupts, (UINT32)mGpioKinds[Kind].BankCount
    ));
    return;
  }

  if (!DsdtDeviceName (Name, "GPI", "GP", Index)) return;
  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a cannot be described; not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  AmlBufferInit (&Banks);
  for (Bank = 0; Bank < mGpioKinds[Kind].BankCount; Bank++) {
    AmlGenInteger (&Banks, mGpioKinds[Kind].Banks[Bank]);
  }
  SunxiDsdAddPackage (&Extra, &Count, "sunxi,irq-banks", &Banks, mGpioKinds[Kind].BankCount);
  AmlBufferFree (&Banks);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", GPIO_HID);
  AmlGenNameInteger (&Device, "_UID", Index);
  DsdtAddCoherency (&Device, Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  DsdtAddTreePath (&Device, Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a), %u interrupt banks\n", __func__, Name, GPIO_HID,
    fdt_get_name (Fdt, Node, NULL), (UINT32)Interrupts));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mGpioCompatible[] = {
  "allwinner,sun60iw2-pinctrl",
  "allwinner,sun60iw2-r-pinctrl",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverGpio = {
  .Name       = "sunxi GPIO",
  .Compatible = mGpioCompatible,
  .Add        = GpioAdd
};
