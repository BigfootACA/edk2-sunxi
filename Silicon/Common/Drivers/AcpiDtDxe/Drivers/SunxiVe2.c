/** @file
  A733 Cedar VE2, the H.264 / H.265 encoder (\_SB.VE02, RADXA901) for
  sunxi_cedar_ve.

  The encoder sits in power domain VE_ENC, off at hand-off; touching it or
  its IOMMU master while off hangs the bus. So: module clock (200 MHz from
  PERI0 600M) and AHB / MBUS gates first, then the domain, PWSR checked,
  then reset and bus gate. If the domain does not come up nothing is
  published. Its window overlaps the decoder's DT reg, so SunxiVe.c trims
  VE00 to 0x2000.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define VE2_HID              "RADXA901"
#define VE2_NAME             "VE02"
#define VE2_MIN_SIZE         0x1000
#define VE2_TOP_DEFAULT      0x800
#define VE2_ENC_IP_VERSION   0x00E4    // in the top block (sunxi_cedar_ve ve_hw.h SUNXI_VE_ENC_IP_VERSION)

#define CCU_AHB_GATE         0x05C0    // bit 1: VE_ENC AHB
#define CCU_MBUS_MAT_GATE    0x05E0    // bit 12: VE_ENC0 MBUS
#define CCU_MBUS_GATE_EN     0x05E4    // bit 1: VE_ENC0_MCLK_EN
#define CCU_VE_ENC0_CLK      0x0A80    // [31] gate, [26:24] source, [4:0] M - 1
#define CCU_VE_BGR           0x0A8C    // [0] VE_ENC0 bus gate, [16] VE_ENC0 reset released

#define PCK_VE_ENC           0x3000    // PPU of power domain 3 (SUN60IW2_PCK_VE_ENC)
#define PPU_PWSR             0x0008
#define PPU_PWSR_ON          0x8
#define PCK_DOMAIN_VE_ENC    3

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
  Clock the encoder, power its domain, then release its reset. Base is
  the encoder register block, read only once the domain is on.
**/
STATIC
EFI_STATUS
Ve2Enable (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN UINTN       Base,
  IN UINT64      Top
  )
{
  UINTN         Ccu, Pck;
  UINT32        Pwsr;
  INT32         Length;
  CONST UINT32  *Domain;
  EFI_STATUS    Status;
  UINT32  BootClock;

  if (!SunxiMediaBootClock (Fdt, Node, &BootClock)) return EFI_UNSUPPORTED;

  Domain = fdt_getprop (Fdt, Node, "power-domains", &Length);
  if ((Domain == NULL) || (Length != 8) || (fdt32_to_cpu (Domain[1]) != PCK_DOMAIN_VE_ENC)) {
    DEBUG ((DEBUG_ERROR, "%a: power-domains is not PCK VE_ENC\n", __func__));
    return EFI_UNSUPPORTED;
  }

  if (EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-ccu", CCU_VE_BGR + 4, &Ccu)) ||
      EFI_ERROR (FindBase (Fdt, "allwinner,sun60iw2-pck", PCK_VE_ENC + PPU_PWSR + 4, &Pck)))
  {
    DEBUG ((DEBUG_ERROR, "%a: CCU or PCK registers not found\n", __func__));
    return EFI_NOT_FOUND;
  }

  Pwsr = MmioRead32 (Pck + PCK_VE_ENC + PPU_PWSR) & 0xF;
  DEBUG ((DEBUG_INFO, "%a: at hand-off PWSR %x, CLK %08x, BGR %08x, AHB %08x, MBUS %08x/%08x\n", __func__,
    Pwsr, MmioRead32 (Ccu + CCU_VE_ENC0_CLK), MmioRead32 (Ccu + CCU_VE_BGR), MmioRead32 (Ccu + CCU_AHB_GATE),
    MmioRead32 (Ccu + CCU_MBUS_MAT_GATE), MmioRead32 (Ccu + CCU_MBUS_GATE_EN)));

  // Module clock first (rate, then gate), with the bus side held in reset.
  MmioWrite32 (Ccu + CCU_VE_ENC0_CLK, BootClock & ~(UINT32)BIT31);
  MmioWrite32 (Ccu + CCU_VE_ENC0_CLK, BootClock);
  MmioOr32 (Ccu + CCU_AHB_GATE, BIT1);
  MmioOr32 (Ccu + CCU_MBUS_MAT_GATE, BIT12);
  MmioOr32 (Ccu + CCU_MBUS_GATE_EN, BIT1);

  if (Pwsr != PPU_PWSR_ON) {
    Status = FdtDeviceSetPowerDomains (Fdt, Node, TRUE);
    Pwsr   = MmioRead32 (Pck + PCK_VE_ENC + PPU_PWSR) & 0xF;
    if (EFI_ERROR (Status) || (Pwsr != PPU_PWSR_ON)) {
      DEBUG ((DEBUG_ERROR, "%a: PCK VE_ENC does not come up (%r, PWSR %x); clock gated again\n", __func__, Status, Pwsr));
      MmioAnd32 (Ccu + CCU_VE_ENC0_CLK, ~(UINT32)BIT31);
      return EFI_NOT_READY;
    }
  }

  // BSP order: reset released, then the bus gate.
  MmioOr32 (Ccu + CCU_VE_BGR, BIT16);
  MmioOr32 (Ccu + CCU_VE_BGR, BIT0);
  MicroSecondDelay (10);

  //
  // The domain is on and the bus clocked: the one register read of the
  // engine, for the log.
  //
  DEBUG ((DEBUG_INFO, "%a: VE_ENC up: PWSR %x, CLK %08x, BGR %08x, encoder IP version %08x\n", __func__,
    MmioRead32 (Pck + PCK_VE_ENC + PPU_PWSR) & 0xF, MmioRead32 (Ccu + CCU_VE_ENC0_CLK), MmioRead32 (Ccu + CCU_VE_BGR),
    MmioRead32 (Base + (UINTN)Top + VE2_ENC_IP_VERSION)));
  return EFI_SUCCESS;
}

STATIC
VOID
Ve2Add (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size, Top = VE2_TOP_DEFAULT;
  UINTN       Count = 0;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one encoder is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  AcpiDtGetInteger (Fdt, Node, "ve_top_reg_offset", &Top);
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < VE2_MIN_SIZE) ||
      ((Base + Size) > MAX_UINT32) || (Top + VE2_ENC_IP_VERSION + 4 > Size))
  {
    DEBUG ((DEBUG_ERROR, "%a: VE2 reg unusable; VE02 not published\n", __func__));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: VE2 interrupt cannot be described; VE02 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  if (EFI_ERROR (Ve2Enable (Fdt, Node, (UINTN)Base, Top))) {
    DEBUG ((DEBUG_ERROR, "%a: VE02 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "ve_top_reg_offset", Top);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", VE2_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, VE2_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, VE2_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx, top + 0x%lx\n", __func__, VE2_NAME, VE2_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size, Top));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

//
// Ahead of gAcpiDriverSunxiVe in List.c: compatibles match by substring,
// and "allwinner,sunxi-cedar-ve" would take this node too.
//
STATIC CONST CHAR8 *CONST  mVe2Compatible[] = {
  "allwinner,sunxi-cedar-ve2",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiVe2 = {
  .Name       = "sunxi Cedar VE2 (encoder)",
  .Compatible = mVe2Compatible,
  .Add        = Ve2Add
};
