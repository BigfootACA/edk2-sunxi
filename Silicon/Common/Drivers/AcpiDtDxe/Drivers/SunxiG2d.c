/** @file
  A733 G2D 2D engine (\_SB.G2D0, _HID RADXA910) for windows-sunxi's
  sunxi_g2d.

  _CRS: the G2D register block (0x05440000, 0x30000) and its interrupt
  (GIC SPI 51). _CCA 0 (bus master, not cache coherent). _DSD: compatible,
  sunxi,soc, sunxi,acpi-interface.

  The driver has no clock or reset control of its own, so the block is made
  usable here: the device tree clocks (bus gate, module clock, MBUS and AHB
  gates of the DE system) are enabled and the G2D and DE-system resets
  released. The DE-system clocks and reset are shared with the display
  engine, which already runs them; enabling them again changes nothing.
  The module clock gets the device tree's assigned rate (300 MHz, from
  PLL_PERI0 300M).

  The engine works on physical addresses (no IOMMU), like the DE.

  IDs and properties: windows-sunxi
  docs/acpi-interface.md, "A733 G2D (RADXA910), interface 1".

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define G2D_HID        "RADXA910"
#define G2D_NAME       "G2D0"
#define G2D_MIN_SIZE   0x29000

//
// CCU registers of the G2D (BSP ccu-sun60iw2.c), for firmware images whose
// CCU driver predates the CLK_G2D / CLK_G2D_GATE / RST_BUS_G2D entries.
// G2D_CLK: [31] gate, [26:24] source (0 = PLL_PERI0 300M), [4:0] M - 1.
// G2D_BGR: [0] bus gate, [16] reset de-asserted.
//
#define CCU_G2D_CLK          0x0A40
#define CCU_G2D_BGR          0x0A44
#define CCU_G2D_BGR_ON       (BIT16 | BIT0)

/**
  Clock and reset the G2D through the CCU registers directly. The DE-system
  power domain, MBUS / AHB gates and reset it also needs belong to the
  display engine, which firmware already runs.
**/
STATIC
EFI_STATUS
G2dEnableDirect (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32   Ccu;
  UINT64  Base, Size;
  UINT32  BootClock;

  if (!SunxiMediaBootClock (Fdt, Node, &BootClock)) return EFI_UNSUPPORTED;

  Ccu = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,sun60iw2-ccu");
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &Base, &Size)) || (Size < CCU_G2D_BGR + 4)) {
    return EFI_NOT_FOUND;
  }

  MmioWrite32 ((UINTN)Base + CCU_G2D_BGR, MmioRead32 ((UINTN)Base + CCU_G2D_BGR) & ~(UINT32)BIT16);
  MmioWrite32 ((UINTN)Base + CCU_G2D_CLK, BootClock);
  MmioWrite32 ((UINTN)Base + CCU_G2D_BGR, MmioRead32 ((UINTN)Base + CCU_G2D_BGR) | CCU_G2D_BGR_ON);
  DEBUG ((DEBUG_INFO, "%a: G2D clocked directly: CLK 0x%08x BGR 0x%08x\n", __func__,
    MmioRead32 ((UINTN)Base + CCU_G2D_CLK), MmioRead32 ((UINTN)Base + CCU_G2D_BGR)));
  return EFI_SUCCESS;
}

STATIC
VOID
G2dAdd (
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
  EFI_STATUS  Status;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one G2D is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < G2D_MIN_SIZE)) {
    DEBUG ((DEBUG_ERROR, "%a: G2D reg unusable; G2D0 not published\n", __func__));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: G2D resources cannot be described; G2D0 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  //
  // Power domain (DE_SYS), assigned module clock rate (300 MHz), clocks on,
  // resets released.
  //
  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "%a: FdtDeviceEnable: %r; programming the CCU directly\n", __func__, Status));
    Status = G2dEnableDirect (Fdt, Node);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: G2D power / clocks / resets: %r; G2D0 not published\n", __func__, Status));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", G2D_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  //
  // Not cache coherent: without _CCA 0 Windows hands sunxi_g2d cached
  // common buffers, and the engine reads stale source data (seen on the
  // A7Z: every job returned the previous job's input).
  //
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, G2D_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, G2D_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx\n", __func__, G2D_NAME, G2D_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mG2dCompatible[] = {
  "allwinner,sunxi-g2d",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiG2d = {
  .Name       = "sunxi G2D",
  .Compatible = mG2dCompatible,
  .Add        = G2dAdd
};
