/** @file
  A733 NSI master QoS at hand-off (Linux sunxi-nsi.c semantics); no ACPI
  device. A port is written only if its power domain is on now; a domain
  the OS cycles loses the setting.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define NSI_IAG_STRIDE        0x200
#define NSI_IAG_MODE          0x10
#define NSI_IAG_PRI_CFG       0x14
#define NSI_IAG_IO_CFG        0x18
#define NSI_PRI_MAX           3
#define NSI_PORT_MAX          31

#define PCK_PPU_STRIDE        0x1000    // PPU of PCK domain n at PCK base + n * 0x1000 (SunxiVe2.c: VE_ENC = 3 at 0x3000)
#define PCK_PPU_PWSR          0x0008
#define PCK_PPU_PWSR_ON       0x8

STATIC
BOOLEAN
NsiReadU32 (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  )
{
  INT32         Length;
  CONST UINT32  *Cell;

  Cell = fdt_getprop (Fdt, Node, Name, &Length);
  if ((Cell == NULL) || (Length != 4)) {
    return FALSE;
  }

  *Value = fdt32_to_cpu (*Cell);
  return TRUE;
}

//
// TRUE when the port's master is powered right now (or has no domain).
//
STATIC
BOOLEAN
NsiPortPowered (
  IN CONST VOID  *Fdt,
  IN INT32       Port,
  IN UINTN       Pck,
  IN UINT64      PckSize
  )
{
  INT32         Length;
  CONST UINT32  *Domain;
  UINT32        Index;

  Domain = fdt_getprop (Fdt, Port, "power-domains", &Length);
  if (Domain == NULL) {
    return TRUE;
  }

  if ((Length != 8) || (Pck == 0)) {
    return FALSE;
  }

  Index = fdt32_to_cpu (Domain[1]);
  if ((UINT64)Index * PCK_PPU_STRIDE + PCK_PPU_PWSR + sizeof (UINT32) > PckSize) {
    return FALSE;
  }

  return (MmioRead32 (Pck + Index * PCK_PPU_STRIDE + PCK_PPU_PWSR) & 0xF) == PCK_PPU_PWSR_ON;
}

STATIC INT32  mNsiNode = -1;

STATIC
VOID
NsiAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  if (Index == 0) {
    mNsiNode = Node;
  }
}

//
// After every device: some drivers (video engines, camera) turn their domain
// on only when they add their device, which may be after this node.
//
STATIC
VOID
NsiEnd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     UINTN               Count
  )
{
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size, PckReg, PckSize = 0;
  UINTN       Pck = 0;
  INT32       Node = mNsiNode;
  INT32       Port, PckNode;
  UINT32      Id, Mode, Pri, Select, Before, Applied = 0, Skipped = 0;
  UINTN       Iag;

  if (Node < 0) {
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < (NSI_PORT_MAX + 1) * NSI_IAG_STRIDE)) {
    DEBUG ((DEBUG_ERROR, "%a: NSI registers not described; QoS left at reset values\n", __func__));
    return;
  }

  PckNode = AcpiDtFindCompatible (Fdt, "allwinner,sun60iw2-pck");
  if ((PckNode >= 0) && !EFI_ERROR (AcpiDtGetReg (Fdt, PckNode, 0, &PckReg, &PckSize))) {
    Pck = (UINTN)PckReg;
  }

  fdt_for_each_subnode (Port, Fdt, Node) {
    if (!AcpiDtIsEnabled (Fdt, Port) || !NsiReadU32 (Fdt, Port, "id", &Id) || (Id > NSI_PORT_MAX)) {
      continue;
    }

    //
    // Only children that carry a setting; the others (npu, gpu, cpu0..) exist for the PMU.
    //
    if (!NsiReadU32 (Fdt, Port, "mode", &Mode) && !NsiReadU32 (Fdt, Port, "pri", &Pri) &&
        !NsiReadU32 (Fdt, Port, "select", &Select))
    {
      continue;
    }

    if (!NsiPortPowered (Fdt, Port, Pck, PckSize)) {
      Skipped++;
      DEBUG ((DEBUG_INFO, "%a: %a (port %u): domain off, not touched\n", __func__, fdt_get_name (Fdt, Port, NULL), Id));
      continue;
    }

    Iag    = (UINTN)Base + Id * NSI_IAG_STRIDE;
    Before = MmioRead32 (Iag + NSI_IAG_PRI_CFG);
    if (NsiReadU32 (Fdt, Port, "mode", &Mode)) {
      MmioAndThenOr32 (Iag + NSI_IAG_MODE, ~(UINT32)0x3, Mode & 0x3);
    }

    if (NsiReadU32 (Fdt, Port, "pri", &Pri) && (Pri <= NSI_PRI_MAX)) {
      MmioAndThenOr32 (Iag + NSI_IAG_PRI_CFG, ~(UINT32)0xF, (Pri << 2) | Pri);
    }

    if (NsiReadU32 (Fdt, Port, "select", &Select)) {
      MmioAndThenOr32 (Iag + NSI_IAG_IO_CFG, ~(UINT32)0x1, Select & 0x1);
    }

    Applied++;
    DEBUG ((DEBUG_INFO, "%a: %a (port %u): PRI %08x -> %08x, MODE %08x IO %08x\n", __func__, fdt_get_name (Fdt, Port, NULL), Id,
      Before, MmioRead32 (Iag + NSI_IAG_PRI_CFG), MmioRead32 (Iag + NSI_IAG_MODE), MmioRead32 (Iag + NSI_IAG_IO_CFG)));
  }

  DEBUG ((DEBUG_INFO, "%a: NSI QoS applied to %u ports, %u skipped (domain off)\n", __func__, Applied, Skipped));
}

STATIC CONST CHAR8 *CONST  mNsiCompatible[] = {
  "allwinner,sunxi-nsi-v2",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiNsi = {
  .Name       = "sunxi NSI QoS",
  .Compatible = mNsiCompatible,
  .Add        = NsiAdd,
  .End        = NsiEnd
};
