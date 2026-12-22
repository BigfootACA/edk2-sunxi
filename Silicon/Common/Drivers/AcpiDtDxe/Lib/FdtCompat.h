/** @file
  The libfdt calls the generator was written against, on MdePkg FdtLib.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_COMPAT_H_
#define FDT_COMPAT_H_

#include <Library/BaseLib.h>
#include <Library/FdtLib.h>

#define fdt32_to_cpu(Value)                    Fdt32ToCpu (Value)
#define fdt_check_header(Fdt)                  FdtCheckHeader (Fdt)
#define fdt_getprop(Fdt, Node, Name, Length)   FdtGetProp ((Fdt), (Node), (Name), (Length))
#define fdt_get_name(Fdt, Node, Length)        FdtGetName ((VOID *)(Fdt), (Node), (Length))
#define fdt_path_offset(Fdt, Path)             FdtPathOffset ((Fdt), (Path))
#define fdt_next_node(Fdt, Node, Depth)        FdtNextNode ((Fdt), (Node), (Depth))
#define fdt_address_cells(Fdt, Node)           FdtAddressCells ((Fdt), (Node))
#define fdt_size_cells(Fdt, Node)              FdtSizeCells ((Fdt), (Node))
#define fdt_parent_offset(Fdt, Node)           FdtParentOffset ((Fdt), (Node))
#define fdt_node_offset_by_phandle(Fdt, Ph)    FdtNodeOffsetByPhandle ((Fdt), (Ph))
#define fdt_get_path(Fdt, Node, Buffer, Size)  FdtGetPath ((VOID *)(Fdt), (Node), (Buffer), (UINT32)(Size))
#define fdt_get_alias(Fdt, Name)               FdtGetAliasNameLen ((Fdt), (Name), (INT32)AsciiStrLen (Name))

#define fdt_for_each_subnode(Node, Fdt, Parent)  FdtForEachSubnode (Node, Fdt, Parent)

#define fdt_for_each_property_offset(Property, Fdt, Node)          \
  for ((Property) = FdtFirstPropertyOffset ((Fdt), (Node));        \
       (Property) >= 0;                                            \
       (Property) = FdtNextPropertyOffset ((Fdt), (Property)))

#ifndef FDT_ERR_BADVALUE
#define FDT_ERR_BADVALUE  15
#endif

/**
  The value of property Offset, its name in *Name.
**/
STATIC inline
CONST VOID *
fdt_getprop_by_offset (
  IN  CONST VOID   *Fdt,
  IN  INT32        Offset,
  OUT CONST CHAR8  **Name,
  OUT INT32        *Length
  )
{
  CONST FDT_PROPERTY  *Property;
  INT32               Size;

  Property = FdtGetPropertyByOffset (Fdt, Offset, &Size);
  if (Property == NULL) {
    return NULL;
  }

  if (Name != NULL) {
    *Name = FdtGetString (Fdt, Fdt32ToCpu (Property->NameOffset), NULL);
  }

  if (Length != NULL) {
    *Length = Size;
  }

  return Property->Data;
}

/**
  The node's phandle, or 0 when it has none.
**/
STATIC inline
UINT32
fdt_get_phandle (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST UINT32  *Cell;
  INT32         Length;

  Cell = FdtGetProp (Fdt, Node, "phandle", &Length);
  if ((Cell == NULL) || (Length != sizeof (UINT32))) {
    Cell = FdtGetProp (Fdt, Node, "linux,phandle", &Length);
    if ((Cell == NULL) || (Length != sizeof (UINT32))) {
      return 0;
    }
  }

  return Fdt32ToCpu (ReadUnaligned32 (Cell));
}

#endif // FDT_COMPAT_H_
