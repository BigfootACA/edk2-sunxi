/** @file
  USB Wi-Fi / Bluetooth module power sequencer (\_SB.WLAN, RADXA410) for
  sunxi_wlan, from the "wifi_power_en" and "wifi_chip_en" fixed
  regulators. Both enables must be active high.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "Sunxi.h"

#define WLAN_HID         "RADXA410"
#define WLAN_COMPATIBLE  "radxa,usb-wlan-power-sequencer-v1"
#define WLAN_RAIL        "wifi_power_en"
#define WLAN_CHIP        "wifi_chip_en"

//
// A GPIO regulator's enable line: <&controller bank pin flags>; the
// regulator is active high only with enable-active-high.
//
STATIC
BOOLEAN
WlanGpio (
  IN  CONST ACPI_CONTEXT  *Context,
  IN  INT32               Node,
  OUT UINT16              *Pin,
  OUT CONST CHAR8         **Controller,
  OUT BOOLEAN             *ActiveLow
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Cells;
  INT32 Length, Target;
  UINT32 Local;

  Cells = fdt_getprop (Fdt, Node, "gpio", &Length);
  if ((Cells == NULL) || (Length < (INT32)(4 * sizeof (UINT32)))) return FALSE;
  Target = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
  *Controller = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
  Local = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
  if ((*Controller == NULL) || (Local > MAX_UINT16)) return FALSE;
  *Pin = (UINT16)Local;
  *ActiveLow = (fdt_getprop (Fdt, Node, "enable-active-high", NULL) == NULL);
  return TRUE;
}

STATIC
INT32
FindRegulator (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Name
  )
{
  CONST CHAR8 *Value;
  INT32 Node;

  for (Node = FdtNodeOffsetByCompatible (Fdt, -1, "regulator-fixed");
       Node >= 0;
       Node = FdtNodeOffsetByCompatible (Fdt, Node, "regulator-fixed"))
  {
    Value = fdt_getprop (Fdt, Node, "regulator-name", NULL);
    if ((Value != NULL) && (AsciiStrCmp (Value, Name) == 0) && AcpiDtIsEnabled (Fdt, Node)) return Node;
  }
  return -1;
}

STATIC
VOID
WlanAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra;
  CONST VOID *Fdt = Context->Fdt;
  CONST CHAR8 *Name, *RailCtl, *ChipCtl;
  UINT16 RailPin, ChipPin;
  BOOLEAN RailLow, ChipLow;
  INT32 Chip;
  UINTN Count = 0;

  Name = fdt_getprop (Fdt, Node, "regulator-name", NULL);
  if ((Name == NULL) || (AsciiStrCmp (Name, WLAN_RAIL) != 0)) return;
  Chip = FindRegulator (Fdt, WLAN_CHIP);
  if ((Chip < 0) ||
      !WlanGpio (Context, Node, &RailPin, &RailCtl, &RailLow) ||
      !WlanGpio (Context, Chip, &ChipPin, &ChipCtl, &ChipLow))
  {
    DEBUG ((DEBUG_WARN, "%a: %a / %a GPIOs not describable; WLAN not published\n", __func__, WLAN_RAIL, WLAN_CHIP));
    return;
  }
  //
  // The sunxi_wlan contract fixes both lines active high.
  //
  if (RailLow || ChipLow) {
    DEBUG ((DEBUG_WARN, "%a: %a / %a not active high; WLAN not published\n", __func__, WLAN_RAIL, WLAN_CHIP));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdGpioOutput (&Resources, RailPin, RailCtl);
  AmlGenRdGpioOutput (&Resources, ChipPin, ChipCtl);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddString (&Extra, &Count, "sunxi,wlan-bus", "usb");

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", WLAN_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  SunxiAddDeviceProperties (&Device, WLAN_COMPATIBLE, &Extra, Count);
  AmlGenDevice (Scope, "WLAN", &Device);
  DEBUG ((DEBUG_INFO, "%a: WLAN is %a, rail %a pin %u, chip enable %a pin %u\n", __func__, WLAN_HID,
    RailCtl, RailPin, ChipCtl, ChipPin));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
  (VOID)Index;
}

STATIC CONST CHAR8 *CONST  mWlanCompatible[] = {
  "regulator-fixed",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiWlan = {
  .Name       = "sunxi USB WLAN power",
  .Compatible = mWlanCompatible,
  .Add        = WlanAdd
};
