/** @file
  Device-tree reading for the ACPI generator: registers, interrupts,
  phandles, compatibles, with an index over the tree.

  Ported from the QcomPkg AcpiTablesDxe DT-to-ACPI generator.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include <Library/FdtHelperLib.h>

#define DT_GIC_SPI   0
#define DT_GIC_PPI   1
#define DT_GIC_ESPI  2
#define DT_GIC_EPPI  3

#define GIC_INTID_SPI_BASE   32
#define GIC_INTID_PPI_BASE   16
#define GIC_INTID_ESPI_BASE  4096
#define GIC_INTID_EPPI_BASE  1056

#define GIC_INTERRUPT_CELLS  3

#define DT_INDEX_MAX_NODES     8192
#define DT_INDEX_MAX_DEPTH     32
#define DT_INDEX_MAX_PHANDLE   4096

STATIC CONST VOID   *mIndexFdt = NULL;
STATIC UINTN        mIndexCount = 0;
STATIC INT32        mIndexPhandle[DT_INDEX_MAX_PHANDLE];
STATIC INT32        mIndexNode[DT_INDEX_MAX_NODES];
STATIC INT32        mIndexParent[DT_INDEX_MAX_NODES];
STATIC CONST CHAR8  *mIndexCompatible[DT_INDEX_MAX_NODES];
STATIC INT32        mIndexCompatibleLength[DT_INDEX_MAX_NODES];

CONST VOID *
AcpiDtGetTree (
  VOID
  )
{
  //
  // The firmware's running tree (the FDT HOB): the one the drivers used,
  // with the node status they left.
  //
  VOID *Fdt = FdtHelperGetHobFdt ();
  if (!Fdt) return NULL;
  if (fdt_check_header (Fdt) != 0) {
    DEBUG ((DEBUG_ERROR, "%a: the FDT HOB is not a device tree\n", __func__));
    return NULL;
  }
  return Fdt;
}

UINT64
AcpiDtReadCells (
  IN CONST UINT32  *Cell,
  IN INT32         Cells
  )
{
  UINT64 Value = 0;
  INT32 Index;
  for (Index = 0; Index < Cells; Index++)
    Value = (Value << 32) | fdt32_to_cpu (Cell[Index]);
  return Value;
}

STATIC
VOID
DtBuildIndex (
  IN CONST VOID  *Fdt
  )
{
  CONST CHAR8 *List;
  INT32 Ancestors[DT_INDEX_MAX_DEPTH];
  INT32 Length, Node, Depth = -1;
  UINT32 Phandle;
  mIndexFdt = Fdt;
  mIndexCount = 0;
  SetMem (Ancestors, sizeof (Ancestors), 0xFF);
  SetMem (mIndexPhandle, sizeof (mIndexPhandle), 0xFF);
  Node = fdt_next_node (Fdt, -1, &Depth);
  while ((Node >= 0) && (mIndexCount < DT_INDEX_MAX_NODES)) {
    if ((Depth < 0) || (Depth >= DT_INDEX_MAX_DEPTH)) break;
    Ancestors[Depth] = Node;
    Phandle = fdt_get_phandle (Fdt, Node);
    if ((Phandle > 0) && (Phandle < DT_INDEX_MAX_PHANDLE)) mIndexPhandle[Phandle] = Node;
    List = fdt_getprop (Fdt, Node, "compatible", &Length);
    if (!List || (Length <= 0)) {
      List = NULL;
      Length = 0;
    }
    mIndexNode[mIndexCount] = Node;
    mIndexParent[mIndexCount] = (Depth > 0) ? Ancestors[Depth - 1] : -1;
    mIndexCompatible[mIndexCount] = List;
    mIndexCompatibleLength[mIndexCount] = Length;
    mIndexCount++;
    Node = fdt_next_node (Fdt, Node, &Depth);
  }
  if (mIndexCount == DT_INDEX_MAX_NODES)
    DEBUG ((
      DEBUG_WARN,
      "%a: the tree has more than %u nodes; the rest fall back to a scan\n",
      __func__, (UINT32)DT_INDEX_MAX_NODES
    ));
}

STATIC
INT32
DtIndexOf (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINTN Low = 0, High, Middle;
  if (Node < 0) return -1;
  if (mIndexFdt != Fdt) DtBuildIndex (Fdt);
  High = mIndexCount;
  while (Low < High) {
    Middle = Low + ((High - Low) / 2);
    if (mIndexNode[Middle] == Node) return (INT32)Middle;
    if (mIndexNode[Middle] < Node) {
      Low = Middle + 1;
    } else {
      High = Middle;
    }
  }
  return -1;
}

INT32
AcpiDtParent (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32 Slot;
  if (Node < 0) return -1;
  Slot = DtIndexOf (Fdt, Node);
  if (Slot >= 0) return mIndexParent[Slot];
  return fdt_parent_offset (Fdt, Node);
}

//
// fdt_node_offset_by_phandle walks the whole tree.  Reading one device's
// interrupts calls it once per entry, so a controller with a hundred of them
// walks the tree ten thousand times; the index answers instead.
//
INT32
AcpiDtNodeByPhandle (
  IN CONST VOID  *Fdt,
  IN UINT32      Phandle
  )
{
  if (mIndexFdt != Fdt) DtBuildIndex (Fdt);
  if ((Phandle > 0) && (Phandle < DT_INDEX_MAX_PHANDLE) && (mIndexPhandle[Phandle] >= 0))
    return mIndexPhandle[Phandle];
  return fdt_node_offset_by_phandle (Fdt, Phandle);
}

CONST CHAR8 *
AcpiDtCompatible (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT INT32       *Length
  )
{
  CONST CHAR8 *List;
  INT32 Size;
  INT32 Slot = DtIndexOf (Fdt, Node);
  if (Slot >= 0) {
    *Length = mIndexCompatibleLength[Slot];
    return mIndexCompatible[Slot];
  }
  List = fdt_getprop (Fdt, Node, "compatible", &Size);
  if (!List || (Size <= 0)) {
    *Length = 0;
    return NULL;
  }
  *Length = Size;
  return List;
}

INT32
AcpiDtFindCompatible (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Compatible
  )
{
  CONST CHAR8 *Entry;
  UINTN Slot;
  INT32 Used;
  if (mIndexFdt != Fdt) DtBuildIndex (Fdt);
  for (Slot = 0; Slot < mIndexCount; Slot++) {
    for (Used = 0; Used < mIndexCompatibleLength[Slot]; Used += (INT32)AsciiStrLen (Entry) + 1) {
      Entry = mIndexCompatible[Slot] + Used;
      if (AsciiStrCmp (Entry, Compatible) == 0) return mIndexNode[Slot];
    }
  }
  return -FDT_ERR_NOTFOUND;
}

BOOLEAN
AcpiDtCompatibleContains (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Fragment
  )
{
  CONST CHAR8 *Entry;
  INT32 Length, Used;
  CONST CHAR8 *List = AcpiDtCompatible (Fdt, Node, &Length);
  if (!List) return FALSE;
  for (Used = 0; Used < Length; Used += (INT32)AsciiStrLen (Entry) + 1) {
    Entry = List + Used;
    if (AsciiStrStr (Entry, Fragment)) return TRUE;
  }
  return FALSE;
}

BOOLEAN
AcpiDtIsCompatible (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Compatible
  )
{
  CONST CHAR8 *Entry;
  INT32 Length, Used;
  CONST CHAR8 *List = AcpiDtCompatible (Fdt, Node, &Length);
  if (!List) return FALSE;
  for (Used = 0; Used < Length; Used += (INT32)AsciiStrLen (Entry) + 1) {
    Entry = List + Used;
    if (AsciiStrCmp (Entry, Compatible) == 0) return TRUE;
  }
  return FALSE;
}

BOOLEAN
AcpiDtIsCoherent (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  return (BOOLEAN)(fdt_getprop (Fdt, Node, "dma-coherent", NULL) != NULL);
}

STATIC
BOOLEAN
DtTranslateAcross (
  IN     CONST VOID  *Fdt,
  IN     INT32       Bus,
  IN OUT UINT64      *Address
  )
{
  CONST UINT32 *Ranges;
  INT32 Length, ChildCells, ParentCells, SizeCells, Stride, Entry;
  UINT64 ChildBase, ParentBase, Span;
  INT32 Parent = AcpiDtParent (Fdt, Bus);
  if (Parent < 0) return FALSE;
  Ranges = fdt_getprop (Fdt, Bus, "ranges", &Length);
  if (!Ranges) return FALSE;
  if (Length == 0) return TRUE;
  ChildCells = fdt_address_cells (Fdt, Bus);
  ParentCells = fdt_address_cells (Fdt, Parent);
  SizeCells = fdt_size_cells (Fdt, Bus);
  if ((ChildCells < 1) || (ParentCells < 1) || (SizeCells < 1)) return FALSE;
  Stride = ChildCells + ParentCells + SizeCells;
  for (Entry = 0; ((Entry + Stride) * (INT32)sizeof (UINT32)) <= Length; Entry += Stride) {
    ChildBase = AcpiDtReadCells (&Ranges[Entry], ChildCells);
    ParentBase = AcpiDtReadCells (&Ranges[Entry + ChildCells], ParentCells);
    Span = AcpiDtReadCells (&Ranges[Entry + ChildCells + ParentCells], SizeCells);
    if ((*Address >= ChildBase) && ((*Address - ChildBase) < Span)) {
      *Address = ParentBase + (*Address - ChildBase);
      return TRUE;
    }
  }
  return FALSE;
}

EFI_STATUS
AcpiDtGetReg (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT64      *Base,
  OUT UINT64      *Size  OPTIONAL
  )
{
  CONST UINT32 *Reg;
  INT32 Length, AddressCells, SizeCells, EntryCells, Bus;
  UINTN Offset;
  INT32 Parent = AcpiDtParent (Fdt, Node);
  if (Parent < 0) return EFI_NOT_FOUND;
  AddressCells = fdt_address_cells (Fdt, Parent);
  SizeCells = fdt_size_cells (Fdt, Parent);
  if ((AddressCells < 1) || (SizeCells < 0)) return EFI_UNSUPPORTED;
  Reg = fdt_getprop (Fdt, Node, "reg", &Length);
  if (!Reg) return EFI_NOT_FOUND;
  EntryCells = AddressCells + SizeCells;
  Offset = Index * (UINTN)EntryCells;
  if ((Offset + (UINTN)EntryCells) * sizeof (UINT32) > (UINTN)Length) return EFI_NOT_FOUND;
  *Base = AcpiDtReadCells (&Reg[Offset], AddressCells);
  if (Size) *Size = (SizeCells > 0) ? AcpiDtReadCells (&Reg[Offset + AddressCells], SizeCells) : 0;
  for (Bus = Parent; Bus > 0; Bus = AcpiDtParent (Fdt, Bus))
    if (!DtTranslateAcross (Fdt, Bus, Base)) break;
  return EFI_SUCCESS;
}

EFI_STATUS
AcpiDtGetRegByName (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Base,
  OUT UINT64       *Size  OPTIONAL
  )
{
  INT32 Length, Offset = 0;
  UINTN Index = 0;
  CONST CHAR8 *Names = fdt_getprop (Fdt, Node, "reg-names", &Length);
  if (!Names) return EFI_NOT_FOUND;
  while (Offset < Length) {
    if (AsciiStrCmp (&Names[Offset], Name) == 0) return AcpiDtGetReg (Fdt, Node, Index, Base, Size);
    Offset += (INT32)AsciiStrSize (&Names[Offset]);
    Index++;
  }
  return EFI_NOT_FOUND;
}

STATIC
INT32
DtInterruptParent (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST UINT32 *Phandle;
  INT32 Length;
  while (Node >= 0) {
    Phandle = fdt_getprop (Fdt, Node, "interrupt-parent", &Length);
    if (Phandle && (Length == sizeof (UINT32)))
      return AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Phandle));
    Node = AcpiDtParent (Fdt, Node);
  }
  return -FDT_ERR_NOTFOUND;
}

STATIC
INT32
DtInterruptCells (
  IN CONST VOID  *Fdt,
  IN INT32       Controller
  )
{
  CONST UINT32 *Cells;
  INT32 Length;
  if (Controller < 0) return -FDT_ERR_NOTFOUND;
  Cells = fdt_getprop (Fdt, Controller, "#interrupt-cells", &Length);
  if (!Cells || (Length != sizeof (UINT32))) return -FDT_ERR_NOTFOUND;
  return (INT32)fdt32_to_cpu (*Cells);
}

STATIC
EFI_STATUS
DtInterruptEntry (
  IN  CONST VOID    *Fdt,
  IN  INT32         Node,
  IN  UINTN         Index,
  OUT INT32         *Controller,
  OUT CONST UINT32  **Cells,
  OUT INT32         *CellCount
  )
{
  CONST UINT32 *List;
  INT32 Length, Cursor, Width;
  UINTN Seen;
  List = fdt_getprop (Fdt, Node, "interrupts-extended", &Length);
  if (List) {
    Length /= (INT32)sizeof (UINT32);
    Cursor = 0;
    Seen = 0;
    while (Cursor < Length) {
      *Controller = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (List[Cursor]));
      Width = DtInterruptCells (Fdt, *Controller);
      if (Width < 0) return EFI_NOT_FOUND;
      if ((Cursor + 1 + Width) > Length) return EFI_NOT_FOUND;
      if (Seen == Index) {
        *Cells = &List[Cursor + 1];
        *CellCount = Width;
        return EFI_SUCCESS;
      }
      Cursor += 1 + Width;
      Seen++;
    }
    return EFI_NOT_FOUND;
  }
  List = fdt_getprop (Fdt, Node, "interrupts", &Length);
  if (!List) return EFI_NOT_FOUND;
  Length /= (INT32)sizeof (UINT32);
  *Controller = DtInterruptParent (Fdt, Node);
  Width = DtInterruptCells (Fdt, *Controller);
  if (Width <= 0) return EFI_NOT_FOUND;
  Cursor = (INT32)Index * Width;
  if ((Cursor + Width) > Length) return EFI_NOT_FOUND;
  *Cells = &List[Cursor];
  *CellCount = Width;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
DtGicInterrupt (
  IN  CONST UINT32  *Cells,
  OUT UINT32        *Gsiv,
  OUT UINT32        *DtFlags  OPTIONAL
  )
{
  UINT32 Space = fdt32_to_cpu (Cells[0]);
  UINT32 Number = fdt32_to_cpu (Cells[1]);
  switch (Space) {
    case DT_GIC_SPI:  *Gsiv = GIC_INTID_SPI_BASE + Number;  break;
    case DT_GIC_PPI:  *Gsiv = GIC_INTID_PPI_BASE + Number;  break;
    case DT_GIC_ESPI: *Gsiv = GIC_INTID_ESPI_BASE + Number; break;
    case DT_GIC_EPPI: *Gsiv = GIC_INTID_EPPI_BASE + Number; break;
    default: return EFI_UNSUPPORTED;
  }
  if (DtFlags) *DtFlags = fdt32_to_cpu (Cells[2]);
  return EFI_SUCCESS;
}

EFI_STATUS
AcpiDtResolveInterrupt (
  IN  CONST VOID    *Fdt,
  IN  INT32         Controller,
  IN  CONST UINT32  *Cells,
  IN  INT32         CellCount,
  OUT UINT32        *Gsiv,
  OUT UINT32        *DtFlags  OPTIONAL
  )
{
  if ((CellCount == GIC_INTERRUPT_CELLS) && AcpiDtIsCompatible (Fdt, Controller, "arm,gic-v3"))
    return DtGicInterrupt (Cells, Gsiv, DtFlags);
  if (CellCount == GIC_INTERRUPT_CELLS) return DtGicInterrupt (Cells, Gsiv, DtFlags);
  return EFI_UNSUPPORTED;
}

EFI_STATUS
AcpiDtGetInterrupt (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT32      *Gsiv,
  OUT UINT32      *DtFlags  OPTIONAL
  )
{
  CONST UINT32 *Cells;
  INT32 Controller, CellCount;
  EFI_STATUS Status = DtInterruptEntry (Fdt, Node, Index, &Controller, &Cells, &CellCount);
  if (EFI_ERROR (Status)) return Status;
  return AcpiDtResolveInterrupt (Fdt, Controller, Cells, CellCount, Gsiv, DtFlags);
}

UINTN
AcpiDtInterruptCount (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST UINT32 *Cells;
  INT32 Controller, CellCount;
  UINTN Count;
  for (Count = 0; ; Count++)
    if (EFI_ERROR (DtInterruptEntry (Fdt, Node, Count, &Controller, &Cells, &CellCount))) break;
  return Count;
}

STATIC
BOOLEAN
DtIsPci (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST CHAR8 *DeviceType = fdt_getprop (Fdt, Node, "device_type", NULL);
  return (BOOLEAN)(DeviceType && (AsciiStrCmp (DeviceType, "pci") == 0));
}

BOOLEAN
AcpiDtIsPciHostBridge (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32 Parent;
  if (!DtIsPci (Fdt, Node)) return FALSE;
  Parent = AcpiDtParent (Fdt, Node);
  if (Parent < 0) return TRUE;
  return (BOOLEAN)!DtIsPci (Fdt, Parent);
}

BOOLEAN
AcpiDtIsEnabled (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST CHAR8 *Status;
  while (Node >= 0) {
    Status = fdt_getprop (Fdt, Node, "status", NULL);
    if (Status && (AsciiStrCmp (Status, "okay") != 0) && (AsciiStrCmp (Status, "ok") != 0))
      return FALSE;
    Node = AcpiDtParent (Fdt, Node);
  }
  return TRUE;
}

EFI_STATUS
AcpiDtGetInteger (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Value
  )
{
  INT32 Length;
  CONST UINT32 *Prop = fdt_getprop (Fdt, Node, Name, &Length);
  if (!Prop) return EFI_NOT_FOUND;
  if (Length == sizeof (UINT32)) {
    *Value = fdt32_to_cpu (*Prop);
  } else if (Length == sizeof (UINT64)) {
    *Value = AcpiDtReadCells (Prop, 2);
  } else {
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

INT32
AcpiDtNodeByAlias (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Alias
  )
{
  CONST CHAR8 *Path = fdt_get_alias (Fdt, Alias);
  if (!Path) return -FDT_ERR_NOTFOUND;
  return fdt_path_offset (Fdt, Path);
}

INT32
AcpiDtStdoutNode (
  IN  CONST VOID   *Fdt,
  OUT CONST CHAR8  **Options  OPTIONAL
  )
{
  CONST CHAR8 *Path;
  CHAR8 Name[64];
  INT32 Chosen, Length;
  UINTN NameLength;
  if (Options) *Options = NULL;
  Chosen = fdt_path_offset (Fdt, "/chosen");
  if (Chosen < 0) return Chosen;
  Path = fdt_getprop (Fdt, Chosen, "stdout-path", &Length);
  if (!Path) return -FDT_ERR_NOTFOUND;
  for (NameLength = 0; Path[NameLength] != '\0' && Path[NameLength] != ':'; NameLength++) {
  }
  if (NameLength >= sizeof (Name)) return -FDT_ERR_BADVALUE;
  CopyMem (Name, Path, NameLength);
  Name[NameLength] = '\0';
  if (Options && (Path[NameLength] == ':')) *Options = &Path[NameLength + 1];
  if (Name[0] == '/') return fdt_path_offset (Fdt, Name);
  return AcpiDtNodeByAlias (Fdt, Name);
}
