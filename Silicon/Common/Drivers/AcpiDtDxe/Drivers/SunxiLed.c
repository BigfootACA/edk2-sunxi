/** @file
  Board GPIO LEDs (\_SB.LEDn, RADXA620) for sunxi_leds: one GpioIo per
  "gpio-leds" child, with label, active-low, default state and trigger as
  parallel packages.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "Sunxi.h"

#define LED_HID          "RADXA620"
#define LED_MAX          16

STATIC
VOID
LedAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra, Labels, Indexes, ActiveLow, States, Triggers;
  CONST VOID *Fdt = Context->Fdt;
  CONST CHAR8 *Controllers[LED_MAX];
  CONST CHAR8 *Controller, *Text;
  CONST UINT32 *Cells;
  CHAR8 Name[5];
  INT32 Child, Length, Target;
  UINT32 Local;
  UINTN Leds = 0, Deps = 0, Count = 0, Dep;

  if (!DsdtDeviceName (Name, "LED", "LE", Index)) return;
  AmlBufferInit (&Resources);
  AmlBufferInit (&Labels);
  AmlBufferInit (&Indexes);
  AmlBufferInit (&ActiveLow);
  AmlBufferInit (&States);
  AmlBufferInit (&Triggers);

  fdt_for_each_subnode (Child, Fdt, Node) {
    if (!AcpiDtIsEnabled (Fdt, Child) || (Leds == LED_MAX)) continue;
    Cells = fdt_getprop (Fdt, Child, "gpios", &Length);
    if ((Cells == NULL) || (Length != (INT32)(4 * sizeof (UINT32)))) {
      DEBUG ((DEBUG_WARN, "%a: %a: no <&gpio bank pin flags>; skipped\n", __func__, fdt_get_name (Fdt, Child, NULL)));
      continue;
    }
    Target = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
    Controller = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
    Local = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
    if ((Controller == NULL) || (Local > MAX_UINT16)) {
      DEBUG ((DEBUG_WARN, "%a: %a: GPIO controller not published; skipped\n", __func__, fdt_get_name (Fdt, Child, NULL)));
      continue;
    }

    AmlGenRdGpioOutput (&Resources, (UINT16)Local, Controller);
    for (Dep = 0; (Dep < Deps) && (AsciiStrCmp (Controllers[Dep], Controller) != 0); Dep++) {
    }
    if (Dep == Deps) Controllers[Deps++] = Controller;

    Text = fdt_getprop (Fdt, Child, "label", NULL);
    AmlGenString (&Labels, (Text != NULL) ? Text : fdt_get_name (Fdt, Child, NULL));
    AmlGenInteger (&Indexes, Leds);
    AmlGenInteger (&ActiveLow, fdt32_to_cpu (Cells[3]) & 1);
    Text = fdt_getprop (Fdt, Child, "default-state", NULL);
    AmlGenString (&States, (Text != NULL) ? Text : "off");
    Text = fdt_getprop (Fdt, Child, "linux,default-trigger", NULL);
    AmlGenString (&Triggers, (Text != NULL) ? Text : "none");
    DEBUG ((DEBUG_INFO, "%a: %a LED %u: %a pin %u%a\n", __func__, Name, (UINT32)Leds, Controller, Local,
      (fdt32_to_cpu (Cells[3]) & 1) ? ", active low" : ""));
    Leds++;
  }

  if (Leds != 0) {
    AmlBufferInit (&Extra);
    SunxiDsdAddCommon (&Extra, &Count, Fdt);
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,led-labels", &Labels, Leds);
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,led-gpio-index", &Indexes, Leds);
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,led-active-low", &ActiveLow, Leds);
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,led-default-state", &States, Leds);
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,led-trigger", &Triggers, Leds);

    AmlBufferInit (&Device);
    AmlGenNameString8 (&Device, "_HID", LED_HID);
    AmlGenNameInteger (&Device, "_UID", Index);
    DsdtAddDependencies (&Device, Controllers, Deps);
    AmlGenCurrentResources (&Device, &Resources);
    DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
    AmlGenDevice (Scope, Name, &Device);
    AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
    DEBUG ((DEBUG_INFO, "%a: %a is %a (%a), %u LED(s)\n", __func__, Name, LED_HID, fdt_get_name (Fdt, Node, NULL), (UINT32)Leds));
    AmlBufferFree (&Device);
    AmlBufferFree (&Extra);
  }

  AmlBufferFree (&Triggers);
  AmlBufferFree (&States);
  AmlBufferFree (&ActiveLow);
  AmlBufferFree (&Indexes);
  AmlBufferFree (&Labels);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mLedCompatible[] = {
  "gpio-leds",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiLed = {
  .Name       = "sunxi GPIO LEDs",
  .Compatible = mLedCompatible,
  .Add        = LedAdd
};
