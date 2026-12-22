/** @file
  A733 watchdog (\_SB.WDT0, RADXA020) for sunxi_watchdog. No interrupt:
  the driver uses whole-system-reset mode. The watchdog is off at hand-off
  (SunxiWatchdogDxe) and has no clock or reset of its own.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "Sunxi.h"
#include "AmlCode.h"

#define WDT_HID   "RADXA020"
#define WDT_NAME  "WDT0"

STATIC
VOID
WdtAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER   Device, Resources, Extra;
  CONST VOID   *Fdt = Context->Fdt;
  UINT64       Base, Size;
  UINTN        Count = 0;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one watchdog is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < 0x20)) {
    DEBUG ((DEBUG_ERROR, "%a: watchdog reg unusable; WDT0 not published\n", __func__));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: watchdog registers cannot be described; WDT0 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", WDT_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, WDT_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, WDT_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx\n", __func__, WDT_NAME, WDT_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mWdtCompatible[] = {
  "allwinner,wdt-v103",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiWdt = {
  .Name       = "sunxi watchdog",
  .Compatible = mWdtCompatible,
  .Add        = WdtAdd
};
