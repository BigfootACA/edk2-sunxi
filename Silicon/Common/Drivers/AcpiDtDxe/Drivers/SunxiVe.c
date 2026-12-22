/** @file
  A733 Cedar VE decoder (\_SB.VE00, RADXA900) for sunxi_cedar_ve.

  The window is trimmed to 0x2000 so it does not overlap VE02. The VE_DEC
  domain, AHB / MBUS gates and SRAM mapping are on at hand-off and only
  checked. Firmware releases reset at the DT boot OPP. PEP0 owns runtime
  divider changes when a valid VF-limited table is available.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define VE_HID       "RADXA900"
#define VE_NAME      "VE00"
#define VE_MIN_SIZE  0x1000
#define VE_DECODER_ONLY_SIZE  0x2000    // with VE2 described: up to the encoder at + 0x2000

#define CCU_VE_AHB_GATE      0x05C0   // bit 0
#define CCU_MBUS_GATE        0x05E0   // bit 14: VE_DEC
#define CCU_MBUS_CLK         0x05E4   // bit 18: VE_DEC
#define CCU_VE_DEC_CLK       0x0A88   // [31] gate, [26:24] source, [4:0] M - 1
#define CCU_VE_BGR           0x0A8C   // [2] VE_DEC bus gate, [18] VE_DEC reset released

#define PCK_VE_DEC           0x2000   // PPU of power domain 2
#define PPU_PWSR             0x0008
#define PPU_PWSR_ON          0x8

#define SYSCFG_SRAM_C        0x0000   // bit 0 = 0: SRAM C to the VE
#define SYSCFG_SRAM_C1       0x0004   // bit 24 = 0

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
  Check what firmware hands over already on, then clock the decoder and
  take it out of reset.
**/
STATIC
EFI_STATUS
VeEnable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINTN   Ccu, Pck;
  UINT64  SysCfg, SysCfgSize;
  UINT32  Pwsr;
  UINT32  BootClock;

  if (!SunxiMediaBootClock (Fdt, Node, &BootClock)) return EFI_UNSUPPORTED;

  if (EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-ccu", CCU_VE_BGR + 4, &Ccu)) ||
      EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-pck", PCK_VE_DEC + PPU_PWSR + 4, &Pck)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Node, 1, &SysCfg, &SysCfgSize)) || (SysCfgSize < SYSCFG_SRAM_C1 + 4))
  {
    DEBUG ((DEBUG_ERROR, "%a: CCU, PCK or system-control registers not found\n", __func__));
    return EFI_NOT_FOUND;
  }

  Pwsr = MmioRead32 (Pck + PCK_VE_DEC + PPU_PWSR) & 0xF;
  if ((Pwsr != PPU_PWSR_ON) ||
      ((MmioRead32 (Ccu + CCU_VE_AHB_GATE) & BIT0) == 0) ||
      ((MmioRead32 (Ccu + CCU_MBUS_GATE) & BIT14) == 0) ||
      ((MmioRead32 (Ccu + CCU_MBUS_CLK) & BIT18) == 0) ||
      ((MmioRead32 ((UINTN)SysCfg + SYSCFG_SRAM_C) & BIT0) != 0) ||
      ((MmioRead32 ((UINTN)SysCfg + SYSCFG_SRAM_C1) & BIT24) != 0))
  {
    DEBUG ((
      DEBUG_ERROR,
      "%a: VE_DEC not ready at hand-off (PWSR %x, AHB %08x, MBUS %08x/%08x, SRAM %08x/%08x)\n",
      __func__,
      Pwsr,
      MmioRead32 (Ccu + CCU_VE_AHB_GATE),
      MmioRead32 (Ccu + CCU_MBUS_GATE),
      MmioRead32 (Ccu + CCU_MBUS_CLK),
      MmioRead32 ((UINTN)SysCfg + SYSCFG_SRAM_C),
      MmioRead32 ((UINTN)SysCfg + SYSCFG_SRAM_C1)
      ));
    return EFI_NOT_READY;
  }

  // BSP order: reset released, then the bus gate, then the module clock.
  MmioOr32 (Ccu + CCU_VE_BGR, BIT18);
  MmioOr32 (Ccu + CCU_VE_BGR, BIT2);
  MmioWrite32 (Ccu + CCU_VE_DEC_CLK, BootClock);
  DEBUG ((DEBUG_INFO, "%a: VE_DEC clocked: CLK %08x BGR %08x\n", __func__,
    MmioRead32 (Ccu + CCU_VE_DEC_CLK), MmioRead32 (Ccu + CCU_VE_BGR)));
  return EFI_SUCCESS;
}

STATIC
VOID
VeAdd (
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
    DEBUG ((DEBUG_WARN, "%a: only one video engine is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < VE_MIN_SIZE) ||
      ((Base + Size) > MAX_UINT32))
  {
    DEBUG ((DEBUG_ERROR, "%a: VE reg unusable; VE00 not published\n", __func__));
    return;
  }

  //
  // The DT reg (0x3000) ends with the encoder's window (0x01C10000, 0x1000),
  // which \_SB.VE02 claims (SunxiVe2.c); the
  // decoder needs only its first 4 KiB.
  //
  if (Size > VE_DECODER_ONLY_SIZE) {
    Size = VE_DECODER_ONLY_SIZE;
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: VE interrupt cannot be described; VE00 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  if (EFI_ERROR (VeEnable (Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: VE00 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", VE_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, VE_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, VE_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx\n", __func__, VE_NAME, VE_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mVeCompatible[] = {
  "allwinner,sunxi-cedar-ve",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiVe = {
  .Name       = "sunxi Cedar VE",
  .Compatible = mVeCompatible,
  .Add        = VeAdd
};
