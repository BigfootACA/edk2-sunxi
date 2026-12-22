/** @file
  A733 crypto engine CE v5 (\_SB.CE00, RADXAA00) for sunxi_crypto.

  Only the non-secure interface is described; no secure world uses the CE
  on this platform. Firmware powers and clocks it (400 MHz) as
  SunxiCeRngDxe does, through the CCU registers when the CCU driver does
  not model them, and enables the TRNG double entropy source.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define CE_HID               "RADXAA00"
#define CE_NAME              "CE00"
#define CE_COMPATIBLE        "allwinner,sunxi-ce"
#define CE_NS_BYTES          0xA0
#define CE_VERSION           5

#define CCU_MBUS_GATE_EN     0x05E4    // bit 2: CE_MCLK_EN
#define CCU_CE_CLK           0x0AC0    // [31] gate, [26:24] source (1 = PERI0_400M), [3:0] M - 1
#define CCU_CE_BGR           0x0AC4    // [0] bus, [1] CE_SYS, [16] RST_BUS_CE, [17] RST_BUS_CE_SY
#define   CE_BGR_ON            (BIT17 | BIT16 | BIT1 | BIT0)

#define CE_LPC               0x00D0
#define   CE_LPC_DBL_ENT       BIT1

STATIC
EFI_STATUS
CeEnableDirect (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32   Ccu;
  UINT64  Base, Size;
  UINT32  BootClock;

  if (!SunxiMediaBootClock (Fdt, Node, &BootClock)) return EFI_UNSUPPORTED;

  Ccu = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,sun60iw2-ccu");
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &Base, &Size)) || (Size < CCU_CE_BGR + 4)) {
    return EFI_NOT_FOUND;
  }

  MmioOr32 ((UINTN)Base + CCU_CE_BGR, BIT17 | BIT16);
  MmioOr32 ((UINTN)Base + CCU_CE_BGR, BIT1 | BIT0);
  MmioOr32 ((UINTN)Base + CCU_MBUS_GATE_EN, BIT2);
  MmioWrite32 ((UINTN)Base + CCU_CE_CLK, BootClock);
  DEBUG ((DEBUG_INFO, "%a: CE clocked directly: CLK %08x BGR %08x MBUS_GATE_EN %08x\n", __func__,
    MmioRead32 ((UINTN)Base + CCU_CE_CLK), MmioRead32 ((UINTN)Base + CCU_CE_BGR),
    MmioRead32 ((UINTN)Base + CCU_MBUS_GATE_EN)));
  return ((MmioRead32 ((UINTN)Base + CCU_CE_BGR) & CE_BGR_ON) == CE_BGR_ON) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
VOID
CeAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size, Rate = 0;
  UINT32      Gsiv, Flags;
  UINTN       Count = 0;
  EFI_STATUS  Status;

  //
  // Matching is by substring: only the CE node itself, not every
  // "allwinner,sunxi-ce..." compatible the drivers ahead of this one left.
  //
  if (!AcpiDtIsCompatible (Fdt, Node, CE_COMPATIBLE)) {
    return;
  }

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one crypto engine is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < CE_NS_BYTES) || ((Base + Size) > MAX_UINT32) ||
      EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 0, &Gsiv, &Flags)))
  {
    DEBUG ((DEBUG_ERROR, "%a: CE reg / interrupt unusable; CE00 not published\n", __func__));
    return;
  }

  Status = FdtDeviceEnable (Fdt, Node);
  if (!EFI_ERROR (Status)) {
    Status = AcpiDtGetInteger (Fdt, Node, "clock-frequency", &Rate);
    if (!EFI_ERROR (Status) && Rate != 0) Status = FdtDeviceSetClockRate (Fdt, Node, "ce_clk", Rate);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "%a: device tree power-up: %r; programming the CCU directly\n", __func__, Status));
    Status = CeEnableDirect (Fdt, Node);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: CE clocks / reset: %r; CE00 not published\n", __func__, Status));
    return;
  }

  MmioOr32 ((UINTN)Base + CE_LPC, CE_LPC_DBL_ENT);

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, CE_NS_BYTES);
  // DT interrupt type 1 / 2 = edge rising / falling (IRQ_TYPE_EDGE_*), 8 = level low.
  AmlGenRdInterrupt (
    &Resources,
    (UINT8)(AML_RD_INT_CONSUMER | (((Flags & 0x3) != 0) ? AML_RD_INT_EDGE : 0) |
            (((Flags & 0xA) != 0) ? AML_RD_INT_ACTIVE_LOW : 0)),
    &Gsiv,
    1
    );

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,ce-version", CE_VERSION);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,ce-nonsecure-owned", 1);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", CE_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, CE_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, CE_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%x, GSIV %u (DT type %u), %lu Hz\n", __func__, CE_NAME, CE_HID,
    fdt_get_name (Fdt, Node, NULL), Base, CE_NS_BYTES, Gsiv, Flags, Rate));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mCeCompatible[] = {
  CE_COMPATIBLE,
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiCe = {
  .Name       = "sunxi crypto engine",
  .Compatible = mCeCompatible,
  .Add        = CeAdd
};
