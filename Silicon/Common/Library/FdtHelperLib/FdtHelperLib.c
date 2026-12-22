/** @file
  Vendor-neutral device tree helpers.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiDxe.h>
#include <Guid/FdtHob.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>

#define FDT_MAX_CELLS  2

STATIC
UINT64
ReadCells (
  IN CONST UINT32  *Cells,
  IN UINT32        Count
  )
{
  UINT64  Value;

  Value = 0;
  while (Count-- > 0) {
    Value = LShiftU64 (Value, 32) | Fdt32ToCpu (*Cells++);
  }

  return Value;
}

STATIC
BOOLEAN
CompatibleMatches (
  IN  CONST VOID          *Fdt,
  IN  INT32               Node,
  IN  CONST CHAR8 *CONST  *CompatList,
  OUT UINTN               *MatchIndex
  )
{
  CONST CHAR8  *Compat;
  INT32        Len;
  UINTN        Index;

  Compat = FdtGetProp (Fdt, Node, "compatible", &Len);
  if ((Compat == NULL) || (Len <= 0)) {
    return FALSE;
  }

  for (Index = 0; CompatList[Index] != NULL; Index++) {
    if (FdtStringListContains (Compat, Len, CompatList[Index]) != 0) {
      *MatchIndex = Index;
      return TRUE;
    }
  }

  return FALSE;
}

INT32
EFIAPI
FdtHelperFindCompatible (
  IN  CONST VOID          *Fdt,
  IN  INT32               StartOffset,
  IN  CONST CHAR8 *CONST  *CompatList,
  OUT UINTN               *MatchIndex OPTIONAL
  )
{
  INT32  Node;
  UINTN  Index;

  //
  // Document order without depth tracking: with a depth, fdt_next_node()
  // stops when it climbs above the start node and returns the offset after
  // its END_NODE, which is not a node when the start node was the last
  // child of its parent (the search then ended early).
  //
  for (Node = FdtNextNode (Fdt, StartOffset, NULL);
       Node >= 0;
       Node = FdtNextNode (Fdt, Node, NULL))
  {
    if (CompatibleMatches (Fdt, Node, CompatList, &Index) &&
        FdtHelperIsAvailable (Fdt, Node))
    {
      if (MatchIndex != NULL) {
        *MatchIndex = Index;
      }

      return Node;
    }
  }

  return -FDT_ERR_NOTFOUND;
}

BOOLEAN
EFIAPI
FdtHelperIsAvailable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST CHAR8  *Status;
  INT32        Len;

  Status = FdtGetProp (Fdt, Node, "status", &Len);
  if ((Status == NULL) || (Len <= 0)) {
    return TRUE;
  }

  return (AsciiStrCmp (Status, "okay") == 0) || (AsciiStrCmp (Status, "ok") == 0);
}

EFI_STATUS
EFIAPI
FdtHelperTranslateAddress (
  IN     CONST VOID  *Fdt,
  IN     INT32       Bus,
  IN OUT UINT64      *Address
  )
{
  INT32         Parent;
  CONST UINT32  *Ranges;
  INT32         Len;
  INT32         ChildAc;
  INT32         ParentAc;
  INT32         ChildSc;
  INT32         Stride;
  INT32         Entry;
  UINT64        ChildBase;
  UINT64        ParentBase;
  UINT64        Size;
  BOOLEAN       Found;

  while (Bus > 0) {
    Parent = FdtParentOffset (Fdt, Bus);
    if (Parent < 0) {
      return EFI_NOT_FOUND;
    }

    Ranges = FdtGetProp (Fdt, Bus, "ranges", &Len);
    if (Ranges == NULL) {
      DEBUG ((DEBUG_WARN, "%a: bus @0x%x has no ranges\n", __func__, Bus));
      return EFI_NOT_FOUND;
    }

    if (Len > 0) {
      ChildAc  = FdtAddressCells (Fdt, Bus);
      ChildSc  = FdtSizeCells (Fdt, Bus);
      ParentAc = FdtAddressCells (Fdt, Parent);
      if ((ChildAc < 1) || (ChildAc > FDT_MAX_CELLS) || (ChildSc < 0) ||
          (ChildSc > FDT_MAX_CELLS) || (ParentAc < 1) || (ParentAc > FDT_MAX_CELLS))
      {
        return EFI_UNSUPPORTED;
      }

      Stride = (ChildAc + ParentAc + ChildSc) * (INT32)sizeof (UINT32);
      Found  = FALSE;
      for (Entry = 0; Entry + Stride <= Len; Entry += Stride) {
        ChildBase  = ReadCells (Ranges, (UINT32)ChildAc);
        ParentBase = ReadCells (Ranges + ChildAc, (UINT32)ParentAc);
        Size       = ReadCells (Ranges + ChildAc + ParentAc, (UINT32)ChildSc);
        Ranges    += ChildAc + ParentAc + ChildSc;
        if ((*Address >= ChildBase) && (*Address - ChildBase < Size)) {
          *Address = ParentBase + (*Address - ChildBase);
          Found    = TRUE;
          break;
        }
      }

      if (!Found) {
        return EFI_NOT_FOUND;
      }
    }

    // An empty "ranges" is an identity mapping.
    Bus = Parent;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FdtHelperGetReg (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT64      *Base,
  OUT UINT64      *Size OPTIONAL
  )
{
  INT32         Parent;
  INT32         Ac;
  INT32         Sc;
  CONST UINT32  *Reg;
  INT32         Len;
  UINTN         Stride;

  Parent = FdtParentOffset (Fdt, Node);
  if (Parent < 0) {
    return EFI_INVALID_PARAMETER;
  }

  Ac = FdtAddressCells (Fdt, Parent);
  Sc = FdtSizeCells (Fdt, Parent);
  if ((Ac < 1) || (Ac > FDT_MAX_CELLS) || (Sc < 0) || (Sc > FDT_MAX_CELLS)) {
    return EFI_UNSUPPORTED;
  }

  Reg = FdtGetProp (Fdt, Node, "reg", &Len);
  if ((Reg == NULL) || (Len <= 0)) {
    return EFI_NOT_FOUND;
  }

  Stride = (UINTN)(Ac + Sc);
  if ((Index + 1) * Stride * sizeof (UINT32) > (UINTN)Len) {
    return EFI_NOT_FOUND;
  }

  Reg  += Index * Stride;
  *Base = ReadCells (Reg, (UINT32)Ac);
  if (Size != NULL) {
    *Size = ReadCells (Reg + Ac, (UINT32)Sc);
  }

  return FdtHelperTranslateAddress (Fdt, Parent, Base);
}

EFI_STATUS
EFIAPI
FdtHelperGetU32 (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  )
{
  CONST UINT32  *Prop;
  INT32         Len;

  Prop = FdtGetProp (Fdt, Node, Name, &Len);
  if ((Prop == NULL) || (Len != sizeof (UINT32))) {
    return EFI_NOT_FOUND;
  }

  *Value = Fdt32ToCpu (*Prop);
  return EFI_SUCCESS;
}

INT32
EFIAPI
FdtHelperResolvePath (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *PathOrAlias,
  IN UINTN        Length
  )
{
  CONST CHAR8  *Path;

  if (Length == 0) {
    return -FDT_ERR_NOTFOUND;
  }

  if (PathOrAlias[0] == '/') {
    return FdtPathOffsetNameLen (Fdt, PathOrAlias, (INT32)Length);
  }

  Path = FdtGetAliasNameLen (Fdt, PathOrAlias, (INT32)Length);
  if (Path == NULL) {
    return -FDT_ERR_NOTFOUND;
  }

  return FdtPathOffset (Fdt, Path);
}

INT32
EFIAPI
FdtHelperGetStdoutNode (
  IN CONST VOID  *Fdt
  )
{
  INT32        Chosen;
  CONST CHAR8  *Path;
  INT32        Len;
  UINTN        NameLen;
  INT32        Node;

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen >= 0) {
    Path = FdtGetProp (Fdt, Chosen, "stdout-path", &Len);
    if (Path == NULL) {
      Path = FdtGetProp (Fdt, Chosen, "linux,stdout-path", &Len);
    }

    if ((Path != NULL) && (Len > 1)) {
      for (NameLen = 0; NameLen < (UINTN)Len - 1; NameLen++) {
        if ((Path[NameLen] == ':') || (Path[NameLen] == '\0')) {
          break;
        }
      }

      Node = FdtHelperResolvePath (Fdt, Path, NameLen);
      if (Node >= 0) {
        return Node;
      }
    }
  }

  return FdtHelperResolvePath (Fdt, "serial0", AsciiStrLen ("serial0"));
}

EFI_STATUS
EFIAPI
FdtHelperGetMemory (
  IN  CONST VOID  *Fdt,
  IN  UINTN       Index,
  OUT UINT64      *Base,
  OUT UINT64      *Size
  )
{
  INT32        Node;
  INT32        Depth;
  CONST CHAR8  *Type;
  INT32        Len;
  UINTN        RegIndex;
  UINTN        Seen;

  Seen  = 0;
  Depth = 0;
  for (Node = FdtNextNode (Fdt, 0, &Depth);
       Node >= 0;
       Node = FdtNextNode (Fdt, Node, &Depth))
  {
    Type = FdtGetProp (Fdt, Node, "device_type", &Len);
    if ((Type == NULL) || (AsciiStrCmp (Type, "memory") != 0) ||
        !FdtHelperIsAvailable (Fdt, Node))
    {
      continue;
    }

    for (RegIndex = 0; !EFI_ERROR (FdtHelperGetReg (Fdt, Node, RegIndex, Base, Size)); RegIndex++) {
      if ((*Size != 0) && (Seen++ == Index)) {
        return EFI_SUCCESS;
      }
    }
  }

  return EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
FdtHelperGetGicInterrupt (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  IN  UINTN       Index,
  OUT UINT32      *Type,
  OUT UINT32      *Number,
  OUT UINT32      *Flags OPTIONAL
  )
{
  CONST UINT32  *Prop;
  INT32         Len;

  Prop = FdtGetProp (Fdt, Node, "interrupts", &Len);
  if ((Prop == NULL) || ((Index + 1) * 3 * sizeof (UINT32) > (UINTN)Len)) {
    return EFI_NOT_FOUND;
  }

  Prop   += Index * 3;
  *Type   = Fdt32ToCpu (Prop[0]);
  *Number = Fdt32ToCpu (Prop[1]);
  if (Flags != NULL) {
    *Flags = Fdt32ToCpu (Prop[2]);
  }

  return EFI_SUCCESS;
}

VOID *
EFIAPI
FdtHelperGetHobFdt (
  VOID
  )
{
  VOID  *Hob;
  VOID  *Fdt;

  Hob = GetFirstGuidHob (&gFdtHobGuid);
  if ((Hob == NULL) || (GET_GUID_HOB_DATA_SIZE (Hob) != sizeof (UINT64))) {
    return NULL;
  }

  Fdt = (VOID *)(UINTN)*(UINT64 *)GET_GUID_HOB_DATA (Hob);
  if (FdtCheckHeader (Fdt) != 0) {
    return NULL;
  }

  return Fdt;
}

BOOLEAN
EFIAPI
FdtHelperIsChosenDevice (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Property
  )
{
  INT32         Chosen;
  CONST UINT32  *Prop;
  INT32         Len;

  Chosen = FdtPathOffset (Fdt, "/chosen");
  Prop   = (Chosen >= 0) ? FdtGetProp (Fdt, Chosen, Property, &Len) : NULL;
  if ((Prop == NULL) || (Len != sizeof (UINT32))) {
    return TRUE;
  }

  return FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (*Prop)) == Node;
}
