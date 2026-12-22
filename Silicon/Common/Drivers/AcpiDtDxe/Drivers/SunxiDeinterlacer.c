/** @file
  A733 de-interlacer DI 3.x (\_SB.DI00, RADXA940) for sunxi_deinterlacer.

  The driver has no clock control: firmware releases the reset and clocks
  the block at 300 MHz (PERI0 600M / 2) in the BSP order. The DE_SYS
  domain, reset and gates the display engine runs are checked, not
  changed; if one is off nothing is published. IOMMU master 9 stays
  bypassed.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define DI_HID       "RADXA940"
#define DI_NAME      "DI00"
#define DI_MIN_SIZE  0x11000    // up to the VOF line buffers at 0x10000 + 4 x 0x140

#define CCU_AHB_GATE         0x05C0   // bit 5: DE AHB
#define CCU_MBUS_GATE        0x05E0   // bit 11: DE system
#define CCU_DI_CLK           0x0A20   // [31] gate, [26:24] source, [4:0] M - 1
#define CCU_DI_BGR           0x0A24   // [0] bus gate, [16] reset de-asserted
#define CCU_DE_SYS_BGR       0x0A74   // [16] DE-system reset de-asserted

#define PCK_DE_SYS           0x1000   // PPU of power domain 1 (SUN60IW2_PCK_DE_SYS)
#define PPU_PWSR             0x0008
#define PPU_PWSR_ON          0x8

STATIC
EFI_STATUS
FindBase (
  IN  CONST VOID   *Fdt,
  IN  CONST CHAR8  *Compatible,
  IN  UINT64       MinSize,
  OUT UINTN        *Base
  )
{
  INT32   Node;
  UINT64  Reg, Size;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, Compatible);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Reg, &Size)) || (Size < MinSize)) {
    return EFI_NOT_FOUND;
  }

  *Base = (UINTN)Reg;
  return EFI_SUCCESS;
}

/**
  Check what the display engine holds on, then take the DI out of reset
  and clock it.
**/
STATIC
EFI_STATUS
DiEnable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINTN   Ccu, Pck;
  UINT32  Pwsr;
  UINT32  BootClock;

  if (!SunxiMediaBootClock (Fdt, Node, &BootClock)) return EFI_UNSUPPORTED;

  if (EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-ccu", CCU_DE_SYS_BGR + 4, &Ccu)) ||
      EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-pck", PCK_DE_SYS + PPU_PWSR + 4, &Pck)))
  {
    DEBUG ((DEBUG_ERROR, "%a: CCU or PCK registers not found\n", __func__));
    return EFI_NOT_FOUND;
  }

  Pwsr = MmioRead32 (Pck + PCK_DE_SYS + PPU_PWSR) & 0xF;
  if ((Pwsr != PPU_PWSR_ON) ||
      ((MmioRead32 (Ccu + CCU_DE_SYS_BGR) & BIT16) == 0) ||
      ((MmioRead32 (Ccu + CCU_AHB_GATE) & BIT5) == 0) ||
      ((MmioRead32 (Ccu + CCU_MBUS_GATE) & BIT11) == 0))
  {
    DEBUG ((
      DEBUG_ERROR,
      "%a: DE system not running at hand-off (PWSR %x, DE_SYS_BGR %08x, AHB %08x, MBUS %08x)\n",
      __func__,
      Pwsr,
      MmioRead32 (Ccu + CCU_DE_SYS_BGR),
      MmioRead32 (Ccu + CCU_AHB_GATE),
      MmioRead32 (Ccu + CCU_MBUS_GATE)
      ));
    return EFI_NOT_READY;
  }

  // BSP order: reset released, module rate, bus gate, module clock on.
  MmioOr32 (Ccu + CCU_DI_BGR, BIT16);
  MmioWrite32 (Ccu + CCU_DI_CLK, BootClock & ~(UINT32)BIT31);
  MmioOr32 (Ccu + CCU_DI_BGR, BIT0);
  MmioWrite32 (Ccu + CCU_DI_CLK, BootClock);
  DEBUG ((DEBUG_INFO, "%a: DI clocked: CLK %08x BGR %08x\n", __func__,
    MmioRead32 (Ccu + CCU_DI_CLK), MmioRead32 (Ccu + CCU_DI_BGR)));
  return EFI_SUCCESS;
}

STATIC
VOID
DiAdd (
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

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one de-interlacer is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < DI_MIN_SIZE)) {
    DEBUG ((DEBUG_ERROR, "%a: DI reg unusable; DI00 not published\n", __func__));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: DI resources cannot be described; DI00 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  if (EFI_ERROR (DiEnable (Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: DI00 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", DI_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  //
  // Not cache coherent (as G2D0): the driver's motion-flag buffers must be
  // uncached common buffers.
  //
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, DI_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, DI_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx\n", __func__, DI_NAME, DI_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mDiCompatible[] = {
  "allwinner,sunxi-deinterlace",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiDeinterlacer = {
  .Name       = "sunxi de-interlacer",
  .Compatible = mDiCompatible,
  .Add        = DiAdd
};
