/** @file
  A733 PCIe root complex as \_SB.PCIn (PNP0A08) plus MCFG. The root port
  is in the DBI, not the ECAM, so the OS sees buses 1..n (_BBN 1).
  Published only when the window suits the static ECAM and the link is up.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include "Sunxi.h"
#include "Pcie.h"

#define SUNXI_PCIE_APP_LINK_STAT  (0x400000 + 0x0E0C)
#define   SUNXI_PCIE_LINK_UP        (BIT1 | BIT0)
#define SUNXI_PCIE_ECAM_ALIGN     SIZE_256MB

// DesignWare v300 has eight 32-vector MSI banks. Its second interrupt
// is the aggregate MSI line. Use the same GIC frame as the MADT.
STATIC
VOID
PcieAddController (
  IN OUT AML_BUFFER  *Scope,
  IN CONST VOID      *Fdt,
  IN INT32           Node,
  IN UINT32          Segment
  )
{
  AML_BUFFER  Device, Resources, Extra;
  INT32       Gic, Len;
  UINT32      Irq, Flags, First, Vectors;
  UINT64      Frame, Distributor;
  CONST UINT32 *Range;
  UINTN       Count = 0;

  Gic = AcpiDtFindCompatible (Fdt, "arm,gic-v3");
  if ((Segment != 0) || (Gic < 0) ||
      EFI_ERROR (AcpiDtGetInteger (Fdt, Gic, "mbi-alias", &Frame)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Gic, 0, &Distributor, NULL)) ||
      (Frame != Distributor) ||
      EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 1, &Irq, &Flags)) || (Flags != 4))
    return;

  Range = fdt_getprop (Fdt, Gic, "mbi-ranges", &Len);
  if (!Range || (Len != 2 * sizeof (*Range))) return;
  First = fdt32_to_cpu (Range[0]);
  Vectors = fdt32_to_cpu (Range[1]);
  if ((First < 32) || (Vectors == 0) || (Vectors > 256) || (First > 1020 - Vectors) ||
      ((Irq >= First) && (Irq < First + Vectors))) return;

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node))) {
    AmlBufferFree (&Resources);
    return;
  }
  AmlGenRdInterrupt (&Resources, AML_RD_INT_CONSUMER, &Irq, 1);
  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "mbi-alias", Frame);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,msi-spi-base", First);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,msi-spi-count", Vectors);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", "RADXA150");
  AmlGenNameInteger (&Device, "_UID", Segment);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, "PCR0", &Device);
  DEBUG ((DEBUG_INFO, "%a: RADXA150 MSI IRQ %u, SPI %u+%u\n", __func__, Irq, First, Vectors));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

//
// ACPI 6.5 6.4.3.5: Word / QWord Address Space descriptor flags.
//
#define RD_SPACE_MEMORY           0
#define RD_SPACE_BUS              2
#define RD_PRODUCER_FIXED         (BIT2 | BIT3)     // producer, positive decode, min/max fixed
#define RD_MEMORY_RW_UNCACHED     BIT0

typedef struct {
  UINT64    Cpu;
  UINT64    Pci;
  UINT64    Size;
} SUNXI_PCIE_RANGE;

STATIC
EFI_STATUS
PcieReadRanges (
  IN  CONST VOID        *Fdt,
  IN  INT32             Node,
  OUT SUNXI_PCIE_RANGE  *Cfg,
  OUT SUNXI_PCIE_RANGE  *Mem
  )
{
  CONST UINT32  *Prop;
  INT32         Length, ParentCells, SizeCells, EntryCells, Index;
  UINT32        Flags;
  SUNXI_PCIE_RANGE  Range;

  ZeroMem (Cfg, sizeof (*Cfg));
  ZeroMem (Mem, sizeof (*Mem));
  ParentCells = fdt_address_cells (Fdt, fdt_parent_offset (Fdt, Node));
  SizeCells   = 2;
  Prop        = fdt_getprop (Fdt, Node, "ranges", &Length);
  if (!Prop || (ParentCells < 1) || (ParentCells > 2)) return EFI_NOT_FOUND;
  EntryCells = 3 + ParentCells + SizeCells;
  for (Index = 0; (Index + 1) * EntryCells * (INT32)sizeof (UINT32) <= Length; Index++) {
    CONST UINT32 *Entry = Prop + Index * EntryCells;
    Flags      = fdt32_to_cpu (Entry[0]);
    Range.Pci  = AcpiDtReadCells (Entry + 1, 2);
    Range.Cpu  = AcpiDtReadCells (Entry + 3, ParentCells);
    Range.Size = AcpiDtReadCells (Entry + 3 + ParentCells, SizeCells);
    switch ((Flags >> 24) & 0x3) {
      case 0:
        if (!Cfg->Size) *Cfg = Range;
        break;
      case 2:
        //
        // The 32-bit non-prefetchable window (SunxiPcieDxe's Host->Mem).
        //
        if (!Mem->Size && !(Flags & BIT30) && ((Range.Cpu + Range.Size) <= SIZE_4GB)) *Mem = Range;
        break;
      default:
        break;
    }
  }
  return (Cfg->Size && Mem->Size) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
VOID
PcieAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST VOID        *Fdt = Context->Fdt;
  ACPI_PCIE         *Pcie = Context->Pcie;
  ACPI_PCIE_BRIDGE  *Bridge;
  AML_BUFFER        Device, Resources;
  SUNXI_PCIE_RANGE  Cfg, Mem;
  CONST UINT32      *Prop;
  INT32             Length;
  UINT64            Dbi;
  UINT32            Segment, BusMin, BusMax, LinkStat;
  CHAR8             Name[5];

  if (!Pcie || (Pcie->Count >= ACPI_PCIE_MAX)) return;
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Dbi, NULL)) ||
      EFI_ERROR (PcieReadRanges (Fdt, Node, &Cfg, &Mem)))
  {
    DEBUG ((DEBUG_ERROR, "%a: bad reg / ranges; not published\n", __func__));
    return;
  }

  BusMin = 0;
  BusMax = 0xFF;
  Prop   = fdt_getprop (Fdt, Node, "bus-range", &Length);
  if (Prop && (Length == 2 * sizeof (UINT32))) {
    BusMin = fdt32_to_cpu (Prop[0]);
    BusMax = fdt32_to_cpu (Prop[1]);
  }

  BusMax = MIN (BusMax, (UINT32)MIN (DivU64x32 (Cfg.Size, SIZE_1MB), 256) - 1);
  if ((BusMin != 0) || (BusMax < 2) || ((Cfg.Cpu & (SUNXI_PCIE_ECAM_ALIGN - 1)) != 0)) {
    DEBUG ((DEBUG_WARN, "%a: config window 0x%lx not usable as ECAM; not published\n", __func__, Cfg.Cpu));
    return;
  }

  //
  // The controller was started by SunxiPcieDxe (clocks on); without a link
  // there is nothing behind the root port to describe.
  //
  LinkStat = MmioRead32 ((UINTN)(Dbi + SUNXI_PCIE_APP_LINK_STAT));
  if ((LinkStat & SUNXI_PCIE_LINK_UP) != SUNXI_PCIE_LINK_UP) {
    DEBUG ((DEBUG_INFO, "%a: link down (0x%x); not published\n", __func__, LinkStat));
    return;
  }

  Prop    = fdt_getprop (Fdt, Node, "linux,pci-domain", &Length);
  Segment = (Prop && (Length == sizeof (UINT32))) ? fdt32_to_cpu (*Prop) : (UINT32)Pcie->Count;

  Bridge = &Pcie->Entries[Pcie->Count];
  ZeroMem (Bridge, sizeof (*Bridge));
  Bridge->DtNode       = Node;
  Bridge->Segment      = Segment;
  Bridge->EcamBase     = Cfg.Cpu;
  Bridge->FirstBus     = BusMin + 1;
  Bridge->LastBus      = BusMax;
  Bridge->MemoryBase   = Mem.Pci;
  Bridge->MemorySize   = Mem.Size;
  Bridge->Coherent     = AcpiDtIsCoherent (Fdt, Node);
  Bridge->FromFirmware = TRUE;
  Bridge->Powered      = TRUE;

  AmlBufferInit (&Resources);
  AmlGenRdWordSpace (
    &Resources, RD_SPACE_BUS, RD_PRODUCER_FIXED, 0,
    (UINT16)Bridge->FirstBus, (UINT16)Bridge->LastBus, 0,
    (UINT16)(Bridge->LastBus - Bridge->FirstBus + 1)
    );
  AmlGenRdQWordSpace (
    &Resources, RD_SPACE_MEMORY, RD_PRODUCER_FIXED, RD_MEMORY_RW_UNCACHED,
    Mem.Pci, Mem.Pci + Mem.Size - 1, Mem.Cpu - Mem.Pci, Mem.Size
    );

  AsciiSPrint (Name, sizeof (Name), "PCI%u", Segment & 0xF);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", "PNP0A08");
  AmlGenNameString8 (&Device, "_CID", "PNP0A03");
  AmlGenNameInteger (&Device, "_UID", Segment);
  AmlGenNameInteger (&Device, "_SEG", Segment);
  AmlGenNameInteger (&Device, "_BBN", Bridge->FirstBus);
  AmlGenNameInteger (&Device, "_CCA", Bridge->Coherent ? 1 : 0);
  AmlGenCurrentResources (&Device, &Resources);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
  Pcie->Count++;
  PcieAddController (Scope, Fdt, Node, Segment);

  DEBUG ((
    DEBUG_INFO,
    "%a: %a segment %u ECAM 0x%lx buses %u-%u, memory 0x%lx+0x%lx%a\n",
    __func__, Name, Segment, Bridge->EcamBase, Bridge->FirstBus, Bridge->LastBus,
    Mem.Pci, Mem.Size, Bridge->Coherent ? ", coherent" : ""
    ));
  (VOID)Index;
}

STATIC CONST CHAR8 *CONST  mPcieCompatible[] = {
  "allwinner,sunxi-pcie-v300-rc",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiPcie = {
  .Name       = "sunxi PCIe",
  .Compatible = mPcieCompatible,
  .Add        = PcieAdd
};
