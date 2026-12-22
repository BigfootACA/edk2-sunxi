/** @file
  The board device tree's /smbios node (AuxiliaryOS smbios-machine table
  binding) turned into SMBIOS structures, one table@HANDLE node each. A
  type it describes replaces every generated structure of that type; the
  other generated structures are kept, moved to free handles if theirs are
  taken, and their handle references follow them.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>

#include "SmbiosDt.h"
#include "SmbiosDtFields.h"

#define HANDLE_LIMIT        0xFF00
#define HANDLE_BITMAP_SIZE  (0x10000 / 8)

typedef struct {
  INT32          Node;          // -1: generated
  UINT8          Type;
  UINT32         Index;         // n-th structure of its type (per source)
  UINT16         Handle;        // as generated / as named in table@HANDLE
  UINT16         Mapped;        // handle in the output
  CONST UINT8    *Base;         // generated structure
  UINTN          Size;
} DT_RECORD;

typedef struct {
  CONST VOID     *Dt;
  UINT32         Version;       // major * 100 + minor
  DT_RECORD      *Records;      // generated first, then described
  UINTN          Count;
  UINTN          Generated;
  BOOLEAN        Replaced[256];
  UINT8          Occupied[HANDLE_BITMAP_SIZE];
  UINT8          *Data;
  UINTN          Size;
  CONST CHAR8    *Strings[255];
  UINTN          StringCount;
  BOOLEAN        Reported;
} DT_BUILDER;

STATIC
UINT64
GetLe (
  IN CONST UINT8  *Bytes,
  IN UINTN        Count
  )
{
  UINT64  Value;

  Value = 0;
  while (Count-- > 0) {
    Value = LShiftU64 (Value, 8) | Bytes[Count];
  }

  return Value;
}

STATIC
VOID
PutLe (
  OUT UINT8   *Bytes,
  IN  UINT64  Value,
  IN  UINTN   Count
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    Bytes[Index] = (UINT8)RShiftU64 (Value, 8 * Index);
  }
}

/**
  Report the first failure (later ones are its consequences) and pass the
  status on.
**/
STATIC
EFI_STATUS
Fail (
  IN DT_BUILDER   *B,
  IN INT32        Node,
  IN CONST CHAR8  *What,
  IN EFI_STATUS   Status
  )
{
  if (!B->Reported) {
    B->Reported = TRUE;
    DEBUG ((
      DEBUG_ERROR,
      "SmbiosDt: %a: %a: %r\n",
      (Node >= 0) ? FdtGetName ((VOID *)B->Dt, Node, NULL) : "smbios",
      What,
      Status
      ));
  }

  return Status;
}

STATIC
BOOLEAN
IsStringList (
  IN CONST CHAR8  *List,
  IN INT32        Size
  )
{
  INT32  At;
  UINTN  Length;

  if ((List == NULL) || (Size < 1) || (List[Size - 1] != '\0')) {
    return FALSE;
  }

  for (At = 0; At < Size; At += (INT32)Length + 1) {
    Length = AsciiStrLen (List + At);
    if (Length == 0) {
      return FALSE;
    }
  }

  return TRUE;
}

/**
  Index of String in the string-list property Name of Node, or -1.
**/
STATIC
INT32
StringListIndex (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name,
  IN CONST CHAR8  *String
  )
{
  CONST CHAR8  *List;
  INT32        Size;
  INT32        At;
  INT32        Index;

  List = FdtGetProp (Fdt, Node, Name, &Size);
  if ((List == NULL) || (Size < 1) || (List[Size - 1] != '\0')) {
    return -1;
  }

  for (At = 0, Index = 0; At < Size; At += (INT32)AsciiStrSize (List + At), Index++) {
    if (AsciiStrCmp (List + At, String) == 0) {
      return Index;
    }
  }

  return -1;
}

STATIC
CONST VOID *
PropertyAt (
  IN  CONST VOID   *Fdt,
  IN  INT32        Offset,
  OUT CONST CHAR8  **Name,
  OUT INT32        *Size
  )
{
  CONST FDT_PROPERTY  *Property;

  Property = FdtGetPropertyByOffset (Fdt, Offset, Size);
  if (Property == NULL) {
    *Name = "";
    return NULL;
  }

  *Name = FdtGetString (Fdt, Fdt32ToCpu (Property->NameOffset), NULL);
  return Property->Data;
}

/**
  A big-endian number: one cell, or two for an 8-byte field.
**/
STATIC
EFI_STATUS
Number (
  IN  CONST VOID  *Value,
  IN  INT32       Size,
  IN  UINTN       Width,
  OUT UINT64      *Out
  )
{
  CONST UINT8  *Bytes;
  UINT64       Result;
  INT32        Index;

  if ((Value == NULL) || (Size != ((Width == 8) ? 8 : 4))) {
    return EFI_INVALID_PARAMETER;
  }

  Bytes  = Value;
  Result = 0;
  for (Index = 0; Index < Size; Index++) {
    Result = LShiftU64 (Result, 8) | Bytes[Index];
  }

  if ((Width < 8) && (RShiftU64 (Result, Width * 8) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  *Out = Result;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Cell (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Out
  )
{
  CONST VOID  *Value;
  INT32       Size;
  UINT64      Result;
  EFI_STATUS  Status;

  Value  = FdtGetProp (Fdt, Node, Name, &Size);
  Status = Number (Value, Size, 4, &Result);
  if (!EFI_ERROR (Status)) {
    *Out = (UINT32)Result;
  }

  return Status;
}

/**
  Size of the structure at Bytes, strings and double NUL included.
**/
STATIC
EFI_STATUS
RecordSize (
  IN  CONST UINT8  *Bytes,
  IN  UINTN        Size,
  OUT UINTN        *Out
  )
{
  UINTN  At;

  if ((Size < 6) || (Bytes[1] < 4) || (Bytes[1] > Size - 2)) {
    return EFI_INVALID_PARAMETER;
  }

  for (At = Bytes[1]; At + 1 < Size; At++) {
    if ((Bytes[At] == 0) && (Bytes[At + 1] == 0)) {
      *Out = At + 2;
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

STATIC
DT_RECORD *
ByType (
  IN DT_BUILDER  *B,
  IN UINTN       Type,
  IN UINTN       Index,
  IN BOOLEAN     Generated
  )
{
  UINTN  At;
  UINTN  End;

  At  = Generated ? 0 : B->Generated;
  End = Generated ? B->Generated : B->Count;
  for ( ; At < End; At++) {
    if ((B->Records[At].Type == Type) && (B->Records[At].Index == Index)) {
      return &B->Records[At];
    }
  }

  return NULL;
}

/**
  The output handle of the generated structure Old had.
**/
STATIC
EFI_STATUS
Remap (
  IN  DT_BUILDER  *B,
  IN  UINT16      Old,
  OUT UINT16      *Out
  )
{
  UINTN  At;

  if ((Old == 0xFFFF) || (Old == 0xFFFE)) {
    *Out = Old;
    return EFI_SUCCESS;
  }

  for (At = 0; At < B->Generated; At++) {
    if (B->Records[At].Handle == Old) {
      *Out = B->Records[At].Mapped;
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

STATIC
BOOLEAN
IsOccupied (
  IN DT_BUILDER  *B,
  IN UINTN       Handle
  )
{
  return (B->Occupied[Handle / 8] & (1 << (Handle % 8))) != 0;
}

STATIC
VOID
Occupy (
  IN DT_BUILDER  *B,
  IN UINTN       Handle
  )
{
  B->Occupied[Handle / 8] |= (UINT8)(1 << (Handle % 8));
}

/**
  Output handles: described structures keep theirs; generated ones keep
  theirs when free, else take the lowest free one. A generated structure
  of a replaced type maps to the described structure with its index.
**/
STATIC
EFI_STATUS
AssignHandles (
  IN DT_BUILDER  *B
  )
{
  DT_RECORD  *R;
  DT_RECORD  *Described;
  UINTN      At;
  UINTN      Handle;

  for (At = B->Generated; At < B->Count; At++) {
    R = &B->Records[At];
    if (IsOccupied (B, R->Handle)) {
      return Fail (B, R->Node, "duplicate handle", EFI_ALREADY_STARTED);
    }

    Occupy (B, R->Handle);
    R->Mapped = R->Handle;
  }

  for (At = 0; At < B->Generated; At++) {
    R = &B->Records[At];
    if (B->Replaced[R->Type]) {
      Described = ByType (B, R->Type, R->Index, FALSE);
      R->Mapped = (Described != NULL) ? Described->Handle : 0xFFFF;
      continue;
    }

    Handle = R->Handle;
    if ((Handle >= HANDLE_LIMIT) || IsOccupied (B, Handle)) {
      for (Handle = 0; Handle < HANDLE_LIMIT && IsOccupied (B, Handle); Handle++) {
      }

      if (Handle == HANDLE_LIMIT) {
        return EFI_OUT_OF_RESOURCES;
      }
    }

    R->Mapped = (UINT16)Handle;
    Occupy (B, Handle);
  }

  return EFI_SUCCESS;
}

STATIC
CONST SMBIOS_DT_FIELD *
Lookup (
  IN CONST SMBIOS_DT_FIELD  *Set,
  IN UINTN                  Count,
  IN UINTN                  Type,
  IN CONST CHAR8            *Name
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    if ((Set[Index].Type == Type) && (AsciiStrCmp (Set[Index].Name, Name) == 0)) {
      return &Set[Index];
    }
  }

  return NULL;
}

/**
  Fields fill-from-system may name: what the system knows better than a
  description written in advance (identifiers, sizes, speeds, counts).
**/
STATIC
BOOLEAN
IsFillable (
  IN CONST SMBIOS_DT_FIELD  *F
  )
{
  UINTN  O;

  O = F->Offset;
  switch (F->Type) {
    case 1:
      return (O == 7) || (F->Kind == KindU);
    case 2:
    case 3:
      return O == 7;
    case 4:
      return (O == 8) || (O == 20) || (O == 22) || ((O >= 35) && (O <= 48) && (O != 40));
    case 7:
      return (O == 7) || (O == 9) || (O == 19) || (O == 23);
    case 16:
      return (O == 7) || (O == 13) || (O == 15);
    case 17:
      return (O == 8) || (O == 10) || (O == 12) || (O == 18) || (O == 21) ||
             (O == 23) || (O == 28) || (O == 32) || (O == 60);
    case 19:
      return (O == 4) || (O == 8) || (O == 15) || (O == 23);
    default:
      return FALSE;
  }
}

STATIC
EFI_STATUS
AddString (
  IN  DT_BUILDER   *B,
  IN  CONST CHAR8  *String,
  OUT UINT8        *Out
  )
{
  UINTN  Index;

  if (*String == '\0') {
    *Out = 0;
    return EFI_SUCCESS;
  }

  for (Index = 0; Index < B->StringCount; Index++) {
    if (AsciiStrCmp (B->Strings[Index], String) == 0) {
      *Out = (UINT8)(Index + 1);
      return EFI_SUCCESS;
    }
  }

  if (B->StringCount == 255) {
    return EFI_BUFFER_TOO_SMALL;
  }

  B->Strings[B->StringCount++] = String;
  *Out                         = (UINT8)B->StringCount;
  return EFI_SUCCESS;
}

/**
  String Index (1-based) of a generated structure; "" for 0, NULL if it
  has no such string.
**/
STATIC
CONST CHAR8 *
BaseString (
  IN CONST DT_RECORD  *R,
  IN UINTN            Index
  )
{
  CONST CHAR8  *String;

  if (Index == 0) {
    return "";
  }

  String = (CONST CHAR8 *)R->Base + R->Base[1];
  while (*String != '\0' && --Index > 0) {
    String += AsciiStrSize (String);
  }

  return ((Index != 0) || (*String == '\0')) ? NULL : String;
}

/**
  "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" in SMBIOS 2.6+ byte order (the
  first three groups little endian).
**/
STATIC
EFI_STATUS
ParseUuid (
  IN  CONST CHAR8  *Text,
  IN  INT32        Size,
  OUT UINT8        *Out
  )
{
  STATIC CONST UINT8  Order[] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
  UINTN               At;
  UINTN               Byte;
  UINTN               Digit;
  UINTN               Value;
  UINTN               Half;
  CHAR8               C;

  if ((Size != 37) || (Text[36] != '\0')) {
    return EFI_INVALID_PARAMETER;
  }

  for (At = 0, Byte = 0; At < 36;) {
    if ((At == 8) || (At == 13) || (At == 18) || (At == 23)) {
      if (Text[At++] != '-') {
        return EFI_INVALID_PARAMETER;
      }

      continue;
    }

    Value = 0;
    for (Half = 0; Half < 2; Half++) {
      C = Text[At++];
      if ((C >= '0') && (C <= '9')) {
        Digit = C - '0';
      } else if ((C >= 'a') && (C <= 'f')) {
        Digit = C - 'a' + 10;
      } else if ((C >= 'A') && (C <= 'F')) {
        Digit = C - 'A' + 10;
      } else {
        return EFI_INVALID_PARAMETER;
      }

      Value = Value * 16 + Digit;
    }

    Out[Order[Byte++]] = (UINT8)Value;
  }

  return EFI_SUCCESS;
}

/**
  A handle field given as a phandle (Value) or as "NAME-type = <TYPE
  INDEX>" naming a generated structure.

  @retval EFI_NOT_FOUND  Neither form is present (or the structure named
                         was not generated).
**/
STATIC
EFI_STATUS
Reference (
  IN  DT_BUILDER   *B,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  IN  CONST VOID   *Value,
  IN  INT32        Size,
  OUT UINT16       *Out
  )
{
  CONST UINT32  *Pair;
  CHAR8         Key[96];
  UINT64        Phandle;
  INT32         Target;
  UINTN         At;
  UINT32        Type;
  UINT32        Index;
  DT_RECORD     *R;

  if (Value != NULL) {
    if (EFI_ERROR (Number (Value, Size, 4, &Phandle))) {
      return EFI_INVALID_PARAMETER;
    }

    Target = FdtNodeOffsetByPhandle (B->Dt, (UINT32)Phandle);
    for (At = B->Generated; At < B->Count; At++) {
      if (B->Records[At].Node == Target) {
        *Out = B->Records[At].Handle;
        return EFI_SUCCESS;
      }
    }

    return EFI_INVALID_PARAMETER;
  }

  AsciiSPrint (Key, sizeof (Key), "%a-type", Name);
  Pair = FdtGetProp (B->Dt, Node, Key, &Size);
  if (Pair == NULL) {
    return EFI_NOT_FOUND;
  }

  if (Size != 8) {
    return EFI_INVALID_PARAMETER;
  }

  Type  = Fdt32ToCpu (ReadUnaligned32 (Pair));
  Index = Fdt32ToCpu (ReadUnaligned32 (Pair + 1));
  if ((Type > 255) || B->Replaced[Type]) {
    return EFI_INVALID_PARAMETER;
  }

  R = ByType (B, Type, Index, TRUE);
  if (R == NULL) {
    return EFI_NOT_FOUND;
  }

  *Out = R->Mapped;
  return EFI_SUCCESS;
}

/**
  Encode field F of structure R from Node (R's node or one of its
  elements) into Out, or copy it from the generated structure when Fill.
**/
STATIC
EFI_STATUS
FieldValue (
  IN  DT_BUILDER             *B,
  IN  DT_RECORD              *R,
  IN  INT32                  Node,
  IN  CONST SMBIOS_DT_FIELD  *F,
  OUT UINT8                  *Out,
  IN  BOOLEAN                Fill
  )
{
  CONST VOID   *Value;
  CONST CHAR8  *String;
  DT_RECORD    *Source;
  CHAR8        Key[96];
  INT32        Size;
  UINTN        Type;
  UINT32       Index;
  UINT64       Number64;
  UINT16       Handle;
  EFI_STATUS   Status;

  Value = FdtGetProp (B->Dt, Node, F->Name, &Size);
  if (Fill) {
    if ((Value != NULL) || !IsFillable (F)) {
      return EFI_INVALID_PARAMETER;
    }

    Type  = R->Type;
    Index = R->Index;
    if (FdtGetProp (B->Dt, R->Node, "system-index", NULL) != NULL) {
      if (EFI_ERROR (Cell (B->Dt, R->Node, "system-index", &Index))) {
        return EFI_INVALID_PARAMETER;
      }
    }

    //
    // Board and enclosure serial numbers come from the system's.
    //
    if (((Type == 2) || (Type == 3)) && (F->Offset == 7)) {
      Type  = 1;
      Index = 0;
    }

    Source = ByType (B, Type, Index, TRUE);
    if ((Source == NULL) || (F->Offset + F->Width > Source->Base[1])) {
      return EFI_UNSUPPORTED;
    }

    if (F->Kind == KindS) {
      String = BaseString (Source, Source->Base[F->Offset]);
      return (String != NULL) ? AddString (B, String, Out) : EFI_INVALID_PARAMETER;
    }

    CopyMem (Out, Source->Base + F->Offset, F->Width);
    return EFI_SUCCESS;
  }

  if (F->Kind == KindH) {
    Handle = 0xFFFF;
    Status = Reference (B, Node, F->Name, Value, Size, &Handle);
    if ((Status == EFI_NOT_FOUND) && (Value == NULL)) {
      AsciiSPrint (Key, sizeof (Key), "%a-type", F->Name);
      if (FdtGetProp (B->Dt, Node, Key, NULL) != NULL) {
        return EFI_NOT_FOUND;
      }

      //
      // Unset: keep what the generated structure of the same type and
      // index referred to, if there is one.
      //
      Source = ByType (B, R->Type, R->Index, TRUE);
      if ((Node == R->Node) && (Source != NULL) && (F->Offset + 2 <= Source->Base[1])) {
        Status = Remap (B, (UINT16)GetLe (Source->Base + F->Offset, 2), &Handle);
      } else {
        Status = EFI_SUCCESS;
      }
    }

    PutLe (Out, Handle, 2);
    return Status;
  }

  if (Value == NULL) {
    if (F->Kind == KindU) {
      SetMem (Out, 16, 0xFF);
    }

    return EFI_SUCCESS;
  }

  switch (F->Kind) {
    case KindN:
      Status = Number (Value, Size, F->Width, &Number64);
      if (!EFI_ERROR (Status)) {
        PutLe (Out, Number64, F->Width);
      }

      return Status;

    case KindS:
      String = Value;
      if ((Size < 1) || (String[Size - 1] != '\0') || (AsciiStrLen (String) != (UINTN)Size - 1)) {
        return EFI_INVALID_PARAMETER;
      }

      return AddString (B, String, Out);

    case KindU:
      return ParseUuid (Value, Size, Out);

    case KindB:
      if (Size != F->Width) {
        return EFI_INVALID_PARAMETER;
      }

      CopyMem (Out, Value, Size);
      return EFI_SUCCESS;

    default:
      return EFI_INVALID_PARAMETER;
  }
}

/**
  Encode the fields of Set for R from Node into Out, growing Length to
  cover them. Fields newer than the description's version are checked but
  left out.
**/
STATIC
EFI_STATUS
EmitFields (
  IN     DT_BUILDER             *B,
  IN     DT_RECORD              *R,
  IN     INT32                  Node,
  IN     CONST SMBIOS_DT_FIELD  *Set,
  IN     UINTN                  Count,
  OUT    UINT8                  *Out,
  IN OUT UINTN                  *Length
  )
{
  CONST SMBIOS_DT_FIELD  *F;
  UINT8                  Scratch[16];
  UINTN                  Index;
  UINTN                  Saved;
  BOOLEAN                Fill;
  BOOLEAN                Current;
  EFI_STATUS             Status;

  for (Index = 0; Index < Count; Index++) {
    F = &Set[Index];
    if (F->Type != R->Type) {
      continue;
    }

    Fill    = (Node == R->Node) && (StringListIndex (B->Dt, Node, "fill-from-system", F->Name) >= 0);
    Current = F->Version <= B->Version;
    Saved   = B->StringCount;
    ZeroMem (Scratch, sizeof (Scratch));
    Status = FieldValue (B, R, Node, F, Current ? Out + F->Offset : Scratch, Fill);
    if (EFI_ERROR (Status)) {
      return Fail (B, Node, F->Name, Status);
    }

    if (!Current) {
      B->StringCount = Saved;
      continue;
    }

    *Length = MAX (*Length, (UINTN)F->Offset + F->Width);
  }

  return EFI_SUCCESS;
}

/**
  Name prefix of the element child nodes of a type with variable data.
**/
STATIC
CONST CHAR8 *
ChildPrefix (
  IN UINTN  Type
  )
{
  switch (Type) {
    case 3:  return "element";
    case 9:  return "peer";
    case 10: return "device";
    case 14: return "item";
    case 15: return "event";
    case 37: return "device";
    case 40: return "entry";
    case 42: return "protocol";
    case 44: return "processor";
    default: return NULL;
  }
}

STATIC
CONST CHAR8 *
HandleArray (
  IN UINTN  Type
  )
{
  switch (Type) {
    case 2:  return "contained-object-handles";
    case 5:  return "memory-module-configuration-handles";
    case 45: return "associated-component-handles";
    default: return NULL;
  }
}

STATIC
BOOLEAN
IsMetadata (
  IN CONST CHAR8  *Name
  )
{
  return (AsciiStrCmp (Name, "type") == 0) ||
         (AsciiStrCmp (Name, "phandle") == 0) ||
         (AsciiStrCmp (Name, "linux,phandle") == 0) ||
         (AsciiStrCmp (Name, "fill-from-system") == 0) ||
         (AsciiStrCmp (Name, "system-index") == 0);
}

/**
  Properties outside the field tables that a type (or its elements) has.
**/
STATIC
BOOLEAN
IsSpecial (
  IN UINTN        Type,
  IN CONST CHAR8  *Name,
  IN BOOLEAN      Child
  )
{
  CONST CHAR8  *Array;

  if (Child) {
    return ((Type == 40) && (AsciiStrCmp (Name, "value") == 0)) ||
           ((Type == 42) && (AsciiStrCmp (Name, "protocol-type-data") == 0)) ||
           ((Type == 44) && (AsciiStrCmp (Name, "processor-specific-data") == 0));
  }

  Array = HandleArray (Type);
  return ((Array != NULL) && (AsciiStrCmp (Name, Array) == 0)) ||
         (((Type == 11) || (Type == 12) || (Type == 13)) && (AsciiStrCmp (Name, "strings") == 0)) ||
         ((Type == 42) && (AsciiStrCmp (Name, "interface-type-specific-data") == 0)) ||
         ((Type == 32) && (AsciiStrCmp (Name, "boot-status-data") == 0));
}

/**
  Reject properties the type does not have (a misspelt field would
  otherwise vanish silently).
**/
STATIC
EFI_STATUS
CheckProperties (
  IN DT_BUILDER  *B,
  IN DT_RECORD   *R,
  IN INT32       Node,
  IN BOOLEAN     Child,
  IN BOOLEAN     Raw
  )
{
  CONST SMBIOS_DT_FIELD  *Set;
  CONST SMBIOS_DT_FIELD  *F;
  CONST CHAR8            *Name;
  CHAR8                  Key[96];
  INT32                  Offset;
  INT32                  Size;
  UINTN                  Count;
  UINTN                  Length;

  Set   = Child ? mElements : mFields;
  Count = Child ? ARRAY_SIZE (mElements) : ARRAY_SIZE (mFields);
  for (Offset = FdtFirstPropertyOffset (B->Dt, Node); Offset >= 0; Offset = FdtNextPropertyOffset (B->Dt, Offset)) {
    PropertyAt (B->Dt, Offset, &Name, &Size);
    if (!Child && IsMetadata (Name)) {
      if (Raw && ((AsciiStrCmp (Name, "fill-from-system") == 0) || (AsciiStrCmp (Name, "system-index") == 0))) {
        return Fail (B, Node, Name, EFI_INVALID_PARAMETER);
      }

      continue;
    }

    if (Raw) {
      if ((AsciiStrCmp (Name, "raw-data") == 0) || (AsciiStrCmp (Name, "strings") == 0)) {
        continue;
      }

      return Fail (B, Node, Name, EFI_INVALID_PARAMETER);
    }

    F = Lookup (Set, Count, R->Type, Name);
    if (!Child && (F == NULL)) {
      F = Lookup (mTrailers, ARRAY_SIZE (mTrailers), R->Type, Name);
    }

    if ((F != NULL) || IsSpecial (R->Type, Name, Child)) {
      continue;
    }

    //
    // FIELD-type = <TYPE INDEX> for a handle field FIELD not set itself.
    //
    Length = AsciiStrLen (Name);
    if ((Length > 5) && (Length - 5 < sizeof (Key)) && (AsciiStrCmp (Name + Length - 5, "-type") == 0)) {
      CopyMem (Key, Name, Length - 5);
      Key[Length - 5] = '\0';
      F               = Lookup (Set, Count, R->Type, Key);
      if ((F != NULL) && (F->Kind == KindH) && (Size == 8) && (FdtGetProp (B->Dt, Node, Key, NULL) == NULL)) {
        continue;
      }
    }

    return Fail (B, Node, Name, EFI_INVALID_PARAMETER);
  }

  if (Child && (FdtFirstSubnode (B->Dt, Node) >= 0)) {
    return Fail (B, Node, "nested element", EFI_INVALID_PARAMETER);
  }

  return EFI_SUCCESS;
}

/**
  The "strings" list of types 11, 12, 13 and raw structures; raw ones keep
  duplicates (their indices are fixed by raw-data).
**/
STATIC
EFI_STATUS
StringArray (
  IN DT_BUILDER  *B,
  IN DT_RECORD   *R,
  IN BOOLEAN     Raw
  )
{
  CONST CHAR8  *List;
  INT32        Size;
  INT32        At;
  UINT8        Index;
  EFI_STATUS   Status;

  List = FdtGetProp (B->Dt, R->Node, "strings", &Size);
  if (List == NULL) {
    return EFI_SUCCESS;
  }

  if (!IsStringList (List, Size)) {
    return EFI_INVALID_PARAMETER;
  }

  for (At = 0; At < Size; At += (INT32)AsciiStrSize (List + At)) {
    if (Raw) {
      if (B->StringCount == 255) {
        return EFI_BUFFER_TOO_SMALL;
      }

      B->Strings[B->StringCount++] = List + At;
    } else {
      Status = AddString (B, List + At, &Index);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
AppendBytes (
  IN     DT_BUILDER   *B,
  IN     INT32        Node,
  IN     CONST CHAR8  *Name,
  OUT    UINT8        *Out,
  IN OUT UINTN        *Length,
  IN     UINTN        Minimum
  )
{
  CONST VOID  *Value;
  INT32       Size;

  Value = FdtGetProp (B->Dt, Node, Name, &Size);
  if (Value == NULL) {
    Size = 0;
  }

  if ((Size < (INT32)Minimum) || (Size > 255 - (INT32)*Length)) {
    return Fail (B, Node, Name, EFI_INVALID_PARAMETER);
  }

  CopyMem (Out + *Length, Value, Size);
  *Length += Size;
  return EFI_SUCCESS;
}

/**
  Variable data: handle arrays, element child nodes, string lists, byte
  blobs, and the fields after them.
**/
STATIC
EFI_STATUS
Variable (
  IN     DT_BUILDER  *B,
  IN     DT_RECORD   *R,
  OUT    UINT8       *Out,
  IN OUT UINTN       *Length
  )
{
  CONST CHAR8   *Array;
  CONST CHAR8   *Prefix;
  CONST CHAR8   *Name;
  CONST UINT32  *Handles;
  UINT8         Item[255];
  UINT8         Tail[16];
  UINTN         Type;
  UINTN         Count;
  UINTN         At;
  UINTN         CountOffset;
  UINTN         Minimum;
  UINTN         First;
  UINTN         Len;
  UINTN         PrefixLength;
  UINTN         Saved;
  INT32         Node;
  INT32         Size;
  INT32         Index;
  UINT16        Handle;
  EFI_STATUS    Status;

  Type        = R->Type;
  Count       = 0;
  At          = *Length;
  CountOffset = 0;
  Minimum     = 0;
  Array       = HandleArray (Type);
  Prefix      = ChildPrefix (Type);
  switch (Type) {
    case 2:
    case 5:
      At          = 15;
      CountOffset = 14;
      break;
    case 3:
      if (B->Version >= 203) {
        At          = 21;
        CountOffset = 19;
      }

      break;
    case 9:
      if (B->Version >= 302) {
        At          = 19;
        CountOffset = 18;
      }

      break;
    case 10:
      At = 4;
      break;
    case 11:
    case 12:
    case 13:
      Status = StringArray (B, R, FALSE);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      Out[4] = (UINT8)B->StringCount;
      if (Type != 13) {
        At = 5;
      }

      break;
    case 15:
      if (B->Version >= 201) {
        At          = 23;
        CountOffset = 21;
      }

      break;
    case 37:
      At          = 7;
      CountOffset = 6;
      break;
    case 40:
      At          = 5;
      CountOffset = 4;
      break;
    case 42:
      At     = (B->Version >= 302) ? 6 : 5;
      First  = At;
      Status = AppendBytes (B, R->Node, "interface-type-specific-data", Out, &At, 4);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      if (B->Version >= 302) {
        Out[5] = (UINT8)(At - First);
        if (At == 255) {
          return EFI_BUFFER_TOO_SMALL;
        }

        CountOffset = At++;
      }

      break;
    case 44:
      At      = 6;
      Minimum = 1;
      break;
    case 45:
      At          = 24;
      CountOffset = 23;
      break;
  }

  if (Array != NULL) {
    Handles = FdtGetProp (B->Dt, R->Node, Array, &Size);
    if (Handles != NULL) {
      if ((Size % 4 != 0) || ((UINTN)(Size / 4) > (255 - At) / 2)) {
        return EFI_BUFFER_TOO_SMALL;
      }

      for (Index = 0; Index < Size / 4; Index++) {
        Status = Reference (B, R->Node, Array, Handles + Index, 4, &Handle);
        if (EFI_ERROR (Status)) {
          return Fail (B, R->Node, Array, Status);
        }

        PutLe (Out + At, Handle, 2);
        At += 2;
        Count++;
      }
    }
  }

  PrefixLength = (Prefix != NULL) ? AsciiStrLen (Prefix) : 0;
  FdtForEachSubnode (Node, B->Dt, R->Node) {
    Name = FdtGetName ((VOID *)B->Dt, Node, NULL);
    if ((Prefix == NULL) || (AsciiStrnCmp (Name, Prefix, PrefixLength) != 0) ||
        ((Name[PrefixLength] != '\0') && (Name[PrefixLength] != '@') && (Name[PrefixLength] != '-')))
    {
      return Fail (B, Node, "element", EFI_INVALID_PARAMETER);
    }

    Status = CheckProperties (B, R, Node, TRUE, FALSE);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Saved = B->StringCount;
    Len   = 0;
    ZeroMem (Item, sizeof (Item));
    Status = EmitFields (B, R, Node, mElements, ARRAY_SIZE (mElements), Item, &Len);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Type == 40) {
      Status  = AppendBytes (B, Node, "value", Item, &Len, 1);
      Item[0] = (UINT8)Len;
    } else if (Type == 42) {
      Len     = 2;
      Status  = AppendBytes (B, Node, "protocol-type-data", Item, &Len, 0);
      Item[1] = (UINT8)(Len - 2);
    } else if (Type == 44) {
      Status  = AppendBytes (B, Node, "processor-specific-data", Item, &Len, 0);
      Item[0] = (UINT8)(Len - 2);
    }

    if (EFI_ERROR (Status)) {
      return Status;
    }

    //
    // Element lists the description's version does not have yet.
    //
    if (((Type == 3) && (B->Version < 203)) || ((Type == 9) && (B->Version < 302)) ||
        ((Type == 15) && (B->Version < 201)) || ((Type == 42) && (B->Version < 302)))
    {
      B->StringCount = Saved;
      continue;
    }

    if (At + Len > 255) {
      return EFI_BUFFER_TOO_SMALL;
    }

    CopyMem (Out + At, Item, Len);
    At += Len;
    Count++;
  }

  if ((Count < Minimum) || ((Type == 44) && (Count != 1))) {
    return EFI_INVALID_PARAMETER;
  }

  if (CountOffset != 0) {
    Out[CountOffset] = (UINT8)Count;
  }

  if ((Type == 3) && (B->Version >= 203)) {
    Out[20] = 3;
  }

  if ((Type == 15) && (B->Version >= 201)) {
    Out[22] = 2;
  }

  Len = 0;
  ZeroMem (Tail, sizeof (Tail));
  Status = EmitFields (B, R, R->Node, mTrailers, ARRAY_SIZE (mTrailers), Tail, &Len);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (At + Len > 255) {
    return EFI_BUFFER_TOO_SMALL;
  }

  CopyMem (Out + At, Tail, Len);
  At += Len;
  if (Type == 32) {
    Status = AppendBytes (B, R->Node, "boot-status-data", Out, &At, 0);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  *Length = At;
  return EFI_SUCCESS;
}

/**
  The SMBIOS version that introduced a structure type; 0 for OEM types and
  unknown ones (those need raw-data).
**/
STATIC
UINT32
FirstVersion (
  IN UINTN  Type
  )
{
  if ((Type <= 12) || (Type == 14) || (Type == 15)) {
    return 200;
  }

  if ((Type == 13) || (Type <= 25)) {
    return 201;
  }

  if (Type <= 30) {
    return 202;
  }

  if ((Type <= 39) || (Type == 126) || (Type == 127)) {
    return 203;
  }

  if (Type <= 42) {
    return 206;
  }

  if (Type == 43) {
    return 301;
  }

  if (Type == 44) {
    return 303;
  }

  if (Type <= 46) {
    return 305;
  }

  return 0;
}

/**
  Encode the described structure R and append it to the output.
**/
STATIC
EFI_STATUS
Emit (
  IN DT_BUILDER  *B,
  IN DT_RECORD   *R
  )
{
  CONST VOID   *Raw;
  CONST CHAR8  *Fill;
  UINT8        Out[255];
  UINTN        Length;
  UINTN        Total;
  UINTN        Index;
  UINTN        Size;
  INT32        RawSize;
  INT32        FillSize;
  INT32        At;
  UINT32       Version;
  UINT8        Sum;
  EFI_STATUS   Status;

  ZeroMem (Out, sizeof (Out));
  Length         = 4;
  B->StringCount = 0;
  Raw            = FdtGetProp (B->Dt, R->Node, "raw-data", &RawSize);
  Status         = CheckProperties (B, R, R->Node, FALSE, Raw != NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Raw != NULL) {
    if ((RawSize > 251) || (FdtFirstSubnode (B->Dt, R->Node) >= 0)) {
      return Fail (B, R->Node, "raw-data", EFI_INVALID_PARAMETER);
    }

    CopyMem (Out + 4, Raw, RawSize);
    Length += RawSize;
    Status  = StringArray (B, R, TRUE);
    if (EFI_ERROR (Status)) {
      return Fail (B, R->Node, "strings", Status);
    }
  } else {
    Version = FirstVersion (R->Type);
    if ((Version == 0) || (B->Version < Version)) {
      return Fail (B, R->Node, "type/version", EFI_INVALID_PARAMETER);
    }

    Fill = FdtGetProp (B->Dt, R->Node, "fill-from-system", &FillSize);
    if (Fill != NULL) {
      if (!IsStringList (Fill, FillSize)) {
        return Fail (B, R->Node, "fill-from-system", EFI_INVALID_PARAMETER);
      }

      for (At = 0; At < FillSize; At += (INT32)AsciiStrSize (Fill + At)) {
        CONST SMBIOS_DT_FIELD  *F;

        F = Lookup (mFields, ARRAY_SIZE (mFields), R->Type, Fill + At);
        if ((F == NULL) || !IsFillable (F)) {
          return Fail (B, R->Node, Fill + At, EFI_INVALID_PARAMETER);
        }
      }
    }

    //
    // Language strings come first: the fields index them.
    //
    if (R->Type == 13) {
      Status = StringArray (B, R, FALSE);
      if (EFI_ERROR (Status)) {
        return Fail (B, R->Node, "strings", Status);
      }
    }

    Status = EmitFields (B, R, R->Node, mFields, ARRAY_SIZE (mFields), Out, &Length);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = Variable (B, R, Out, &Length);
    if (EFI_ERROR (Status)) {
      return Fail (B, R->Node, "variable fields", Status);
    }

    if ((R->Type == 0) && (B->Version >= 201) && (B->Version < 203)) {
      Length = 19;
    }
  }

  Out[0] = R->Type;
  Out[1] = (UINT8)Length;
  PutLe (Out + 2, R->Handle, 2);
  if ((R->Type == 31) && (Raw == NULL)) {
    Out[4] = 0;
    Sum    = 0;
    for (Index = 0; Index < Length; Index++) {
      Sum = (UINT8)(Sum + Out[Index]);
    }

    Out[4] = (UINT8)(0 - Sum);
  }

  Total = Length + 1 + ((B->StringCount == 0) ? 1 : 0);
  for (Index = 0; Index < B->StringCount; Index++) {
    Total += AsciiStrSize (B->Strings[Index]);
  }

  if (Total > SMBIOS_DT_LIMIT - B->Size) {
    return Fail (B, R->Node, "table size", EFI_BUFFER_TOO_SMALL);
  }

  CopyMem (B->Data + B->Size, Out, Length);
  B->Size += Length;
  for (Index = 0; Index < B->StringCount; Index++) {
    Size = AsciiStrSize (B->Strings[Index]);
    CopyMem (B->Data + B->Size, B->Strings[Index], Size);
    B->Size += Size;
  }

  B->Data[B->Size++] = 0;
  if (B->StringCount == 0) {
    B->Data[B->Size++] = 0;
  }

  return EFI_SUCCESS;
}

/**
  Append generated structure R under its output handle, with its handle
  fields following the structures they name.
**/
STATIC
EFI_STATUS
EmitGenerated (
  IN DT_BUILDER  *B,
  IN DT_RECORD   *R
  )
{
  CONST SMBIOS_DT_FIELD  *F;
  UINT8                  *Out;
  UINTN                  Index;
  UINT16                 Handle;
  EFI_STATUS             Status;

  if (R->Size > SMBIOS_DT_LIMIT - B->Size) {
    return Fail (B, -1, "table size", EFI_BUFFER_TOO_SMALL);
  }

  Out = B->Data + B->Size;
  CopyMem (Out, R->Base, R->Size);
  PutLe (Out + 2, R->Mapped, 2);
  for (Index = 0; Index < ARRAY_SIZE (mFields); Index++) {
    F = &mFields[Index];
    if ((F->Type != R->Type) || (F->Kind != KindH) || (F->Offset + 2 > Out[1])) {
      continue;
    }

    Status = Remap (B, (UINT16)GetLe (Out + F->Offset, 2), &Handle);
    if (EFI_ERROR (Status)) {
      return Fail (B, -1, "generated handle reference", Status);
    }

    PutLe (Out + F->Offset, Handle, 2);
  }

  B->Size += R->Size;
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
HandleKnown (
  IN CONST UINT8  *Handles,
  IN UINTN        Handle
  )
{
  return (Handle >= 0xFFFE) || ((Handles[Handle / 8] & (1 << (Handle % 8))) != 0);
}

STATIC
BOOLEAN
FieldsValid (
  IN CONST UINT8            *Bytes,
  IN UINTN                  Length,
  IN CONST SMBIOS_DT_FIELD  *Set,
  IN UINTN                  Count,
  IN UINTN                  Type,
  IN UINTN                  Strings,
  IN CONST UINT8            *Handles
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    if ((Set[Index].Type != Type) || (Set[Index].Offset + Set[Index].Width > Length)) {
      continue;
    }

    if ((Set[Index].Kind == KindS) && (Bytes[Set[Index].Offset] > Strings)) {
      return FALSE;
    }

    if ((Set[Index].Kind == KindH) && !HandleKnown (Handles, (UINTN)GetLe (Bytes + Set[Index].Offset, 2))) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
BOOLEAN
HandleArrayValid (
  IN CONST UINT8  *Bytes,
  IN UINTN        At,
  IN UINTN        Count,
  IN CONST UINT8  *Handles
  )
{
  UINTN  Index;

  if (At + Count * 2 > Bytes[1]) {
    return FALSE;
  }

  for (Index = 0; Index < Count; Index++) {
    if (!HandleKnown (Handles, (UINTN)GetLe (Bytes + At + Index * 2, 2))) {
      return FALSE;
    }
  }

  return TRUE;
}

/**
  Check one structure's references and variable data.
**/
STATIC
BOOLEAN
RecordValid (
  IN CONST UINT8  *R,
  IN UINTN        End,
  IN CONST UINT8  *Handles
  )
{
  UINTN  Type;
  UINTN  Length;
  UINTN  Strings;
  UINTN  At;
  UINTN  Start;
  UINTN  Count;
  UINTN  Stride;
  UINTN  Index;
  UINTN  N;

  Type    = R[0];
  Length  = R[1];
  Strings = 0;
  for (At = Length; At + 1 < End && R[At] != 0; At += AsciiStrSize ((CONST CHAR8 *)R + At)) {
    Strings++;
  }

  if ((Strings > 255) || !FieldsValid (R, Length, mFields, ARRAY_SIZE (mFields), Type, Strings, Handles)) {
    return FALSE;
  }

  if (((Type == 2) || (Type == 5)) && (Length >= 15) && !HandleArrayValid (R, 15, R[14], Handles)) {
    return FALSE;
  }

  if ((Type == 45) && (Length >= 24) && !HandleArrayValid (R, 24, R[23], Handles)) {
    return FALSE;
  }

  Start  = 0;
  Count  = 0;
  Stride = 0;
  switch (Type) {
    case 3:
      if (Length >= 21) {
        Start  = 21;
        Count  = R[19];
        Stride = R[20];
        if ((Count != 0) && (Stride < 3)) {
          return FALSE;
        }
      }

      break;
    case 9:
      if (Length >= 19) {
        Start  = 19;
        Count  = R[18];
        Stride = 5;
      }

      break;
    case 10:
      if ((Length - 4) % 2 != 0) {
        return FALSE;
      }

      Start  = 4;
      Count  = (Length - 4) / 2;
      Stride = 2;
      break;
    case 14:
      if (Length >= 5) {
        if ((Length - 5) % 3 != 0) {
          return FALSE;
        }

        Start  = 5;
        Count  = (Length - 5) / 3;
        Stride = 3;
      }

      break;
    case 15:
      if (Length >= 23) {
        Start  = 23;
        Count  = R[21];
        Stride = R[22];
        if ((Count != 0) && (Stride < 2)) {
          return FALSE;
        }
      }

      break;
    case 37:
      if (Length >= 7) {
        Start  = 7;
        Count  = R[6];
        Stride = 3;
      }

      break;
    case 40:
      if (Length >= 5) {
        Start = 5;
        Count = R[4];
      }

      break;
    case 42:
      if (Length >= 11) {
        Start = 6 + R[5];
        if (Start > Length) {
          return FALSE;
        }

        if (Start < Length) {
          Count = R[Start++];
        }
      }

      break;
    case 44:
      if (Length >= 8) {
        Start = 6;
        Count = 1;
      }

      break;
  }

  for (Index = 0; Index < Count; Index++) {
    N = Stride;
    if ((Type == 40) || (Type == 44)) {
      if (Start >= Length) {
        return FALSE;
      }

      N = (Type == 40) ? R[Start] : 2 + R[Start];
    } else if (Type == 42) {
      if (Start + 2 > Length) {
        return FALSE;
      }

      N = 2 + R[Start + 1];
    }

    if ((N == 0) || (Start + N > Length) || ((Type == 40) && (N < 6)) || ((Type == 44) && (N < 2))) {
      return FALSE;
    }

    if (!FieldsValid (R + Start, N, mElements, ARRAY_SIZE (mElements), Type, Strings, Handles)) {
      return FALSE;
    }

    Start += N;
  }

  if ((Start > Length) || (((Type == 11) || (Type == 12)) && (Length >= 5) && (R[4] != Strings))) {
    return FALSE;
  }

  if ((Type == 3) && (Length >= 21) &&
      !FieldsValid (R + Start, Length - Start, mTrailers, ARRAY_SIZE (mTrailers), Type, Strings, Handles))
  {
    return FALSE;
  }

  return TRUE;
}

EFI_STATUS
SmbiosDtValidate (
  IN CONST UINT8  *Data,
  IN UINTN        Size
  )
{
  UINT8       *Handles;
  UINTN       At;
  UINTN       End;
  UINTN       Handle;
  EFI_STATUS  Status;

  if ((Data == NULL) || (Size == 0) || (Size > SMBIOS_DT_LIMIT)) {
    return EFI_INVALID_PARAMETER;
  }

  Handles = AllocateZeroPool (HANDLE_BITMAP_SIZE);
  if (Handles == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = EFI_INVALID_PARAMETER;
  for (At = 0; At < Size; At += End) {
    if (EFI_ERROR (RecordSize (Data + At, Size - At, &End))) {
      goto Done;
    }

    Handle = (UINTN)GetLe (Data + At + 2, 2);
    if ((Handles[Handle / 8] & (1 << (Handle % 8))) != 0) {
      goto Done;
    }

    Handles[Handle / 8] |= (UINT8)(1 << (Handle % 8));
    if ((Data[At] == 127) && ((End != 6) || (At + End != Size))) {
      goto Done;
    }

    if ((At + End == Size) && (Data[At] != 127)) {
      goto Done;
    }
  }

  for (At = 0; At < Size; At += End) {
    RecordSize (Data + At, Size - At, &End);
    if (!RecordValid (Data + At, End, Handles)) {
      DEBUG ((DEBUG_ERROR, "SmbiosDt: invalid type %u structure 0x%x\n", Data[At], (UINTN)GetLe (Data + At + 2, 2)));
      goto Done;
    }
  }

  Status = EFI_SUCCESS;

Done:
  FreePool (Handles);
  return Status;
}

EFI_STATUS
SmbiosDtBuild (
  IN  CONST VOID   *Dt,
  IN  CONST UINT8  *Baseline,
  IN  UINTN        BaselineSize,
  OUT UINT8        **Data,
  OUT UINTN        *DataSize,
  OUT UINT8        Version[3]
  )
{
  DT_BUILDER    *B;
  DT_RECORD     *R;
  DT_RECORD     *Old;
  CONST UINT32  *Cells;
  CONST CHAR8   *Name;
  CONST CHAR8   *Digit;
  UINT32        *Indices;
  UINT8         Terminator[6];
  UINTN         Capacity;
  UINTN         At;
  UINTN         End;
  UINTN         Handle;
  UINT32        Major;
  UINT32        Minor;
  UINT32        DocRev;
  UINT32        Type;
  UINT32        Phandle;
  UINT32        Legacy;
  UINT32        SystemIndex;
  INT32         Smbios;
  INT32         Node;
  INT32         Length;
  EFI_STATUS    Status;

  if ((BaselineSize > SMBIOS_DT_LIMIT) || ((Baseline == NULL) && (BaselineSize != 0))) {
    return EFI_INVALID_PARAMETER;
  }

  Smbios = FdtPathOffset (Dt, "/smbios");
  if (Smbios < 0) {
    return EFI_NOT_FOUND;
  }

  Cells = FdtGetProp (Dt, Smbios, "version", &Length);
  if ((Cells == NULL) || (Length != 12)) {
    return EFI_INVALID_PARAMETER;
  }

  Major  = Fdt32ToCpu (ReadUnaligned32 (Cells));
  Minor  = Fdt32ToCpu (ReadUnaligned32 (Cells + 1));
  DocRev = Fdt32ToCpu (ReadUnaligned32 (Cells + 2));
  if ((Major < 2) || (Major > 3) || (Minor > ((Major == 2) ? 8U : 9U)) || (DocRev > 255)) {
    DEBUG ((DEBUG_ERROR, "SmbiosDt: unsupported version %u.%u.%u\n", Major, Minor, DocRev));
    return EFI_INVALID_PARAMETER;
  }

  B       = AllocateZeroPool (sizeof (*B));
  Indices = AllocateZeroPool (256 * sizeof (*Indices));
  if ((B == NULL) || (Indices == NULL)) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  B->Dt      = Dt;
  B->Version = Major * 100 + Minor;
  Capacity   = BaselineSize / 6 + 1;
  FdtForEachSubnode (Node, Dt, Smbios) {
    Capacity++;
  }

  if (Capacity > HANDLE_LIMIT) {
    Status = EFI_BUFFER_TOO_SMALL;
    goto Done;
  }

  B->Records = AllocateZeroPool (Capacity * sizeof (*B->Records));
  B->Data    = AllocatePool (SMBIOS_DT_LIMIT);
  if ((B->Records == NULL) || (B->Data == NULL)) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  //
  // The generated structures, numbered per type.
  //
  for (At = 0; At < BaselineSize; At += End) {
    Status = RecordSize (Baseline + At, BaselineSize - At, &End);
    if (EFI_ERROR (Status)) {
      goto Done;
    }

    Handle = (UINTN)GetLe (Baseline + At + 2, 2);
    Type   = Baseline[At];
    if (IsOccupied (B, Handle) || ((Type == 127) && (At + End != BaselineSize))) {
      Status = EFI_INVALID_PARAMETER;
      goto Done;
    }

    Occupy (B, Handle);
    R         = &B->Records[B->Count++];
    R->Node   = -1;
    R->Type   = (UINT8)Type;
    R->Index  = Indices[Type]++;
    R->Handle = (UINT16)Handle;
    R->Base   = Baseline + At;
    R->Size   = End;
  }

  B->Generated = B->Count;
  ZeroMem (B->Occupied, sizeof (B->Occupied));
  ZeroMem (Indices, 256 * sizeof (*Indices));

  //
  // The described structures: table@HANDLE with a type.
  //
  FdtForEachSubnode (Node, Dt, Smbios) {
    Name = FdtGetName ((VOID *)Dt, Node, NULL);
    if ((AsciiStrnCmp (Name, "table@", 6) != 0) || (Name[6] == '\0')) {
      Status = Fail (B, Node, "node name", EFI_INVALID_PARAMETER);
      goto Done;
    }

    Handle = 0;
    for (Digit = Name + 6; *Digit != '\0'; Digit++) {
      if ((*Digit >= '0') && (*Digit <= '9')) {
        Handle = Handle * 16 + (*Digit - '0');
      } else if ((*Digit >= 'a') && (*Digit <= 'f')) {
        Handle = Handle * 16 + (*Digit - 'a' + 10);
      } else {
        Handle = HANDLE_LIMIT;
      }

      if (Handle >= HANDLE_LIMIT) {
        break;
      }
    }

    if ((Handle >= HANDLE_LIMIT) || EFI_ERROR (Cell (Dt, Node, "type", &Type)) || (Type > 255)) {
      Status = Fail (B, Node, "type/handle", EFI_INVALID_PARAMETER);
      goto Done;
    }

    Phandle = 0;
    if (FdtGetProp (Dt, Node, "phandle", NULL) != NULL) {
      if (EFI_ERROR (Cell (Dt, Node, "phandle", &Phandle)) || (Phandle == 0) || (Phandle == MAX_UINT32) ||
          (FdtNodeOffsetByPhandle (Dt, Phandle) != Node))
      {
        Status = Fail (B, Node, "phandle", EFI_INVALID_PARAMETER);
        goto Done;
      }
    }

    if (FdtGetProp (Dt, Node, "linux,phandle", NULL) != NULL) {
      if (EFI_ERROR (Cell (Dt, Node, "linux,phandle", &Legacy)) || (Legacy == 0) || (Legacy == MAX_UINT32) ||
          ((Phandle != 0) && (Legacy != Phandle)) || (FdtNodeOffsetByPhandle (Dt, Legacy) != Node))
      {
        Status = Fail (B, Node, "linux,phandle", EFI_INVALID_PARAMETER);
        goto Done;
      }
    }

    if ((FdtGetProp (Dt, Node, "system-index", NULL) != NULL) && EFI_ERROR (Cell (Dt, Node, "system-index", &SystemIndex))) {
      Status = Fail (B, Node, "system-index", EFI_INVALID_PARAMETER);
      goto Done;
    }

    R                  = &B->Records[B->Count++];
    R->Node            = Node;
    R->Type            = (UINT8)Type;
    R->Index           = Indices[Type]++;
    R->Handle          = (UINT16)Handle;
    B->Replaced[Type] = TRUE;
  }

  if (Indices[127] > 1) {
    Status = EFI_INVALID_PARAMETER;
    goto Done;
  }

  Status = AssignHandles (B);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  for (At = B->Generated; At < B->Count && !EFI_ERROR (Status); At++) {
    if (B->Records[At].Type != 127) {
      Status = Emit (B, &B->Records[At]);
    }
  }

  for (At = 0; At < B->Generated && !EFI_ERROR (Status); At++) {
    if (!B->Replaced[B->Records[At].Type] && (B->Records[At].Type != 127)) {
      Status = EmitGenerated (B, &B->Records[At]);
    }
  }

  if (EFI_ERROR (Status)) {
    goto Done;
  }

  R = ByType (B, 127, 0, FALSE);
  if (R != NULL) {
    Status = Emit (B, R);
  } else {
    Old    = ByType (B, 127, 0, TRUE);
    Handle = (Old != NULL) ? Old->Mapped : 127;
    if ((Old == NULL) && IsOccupied (B, Handle)) {
      for (Handle = 0; Handle < HANDLE_LIMIT && IsOccupied (B, Handle); Handle++) {
      }
    }

    if (Handle >= HANDLE_LIMIT) {
      Status = EFI_OUT_OF_RESOURCES;
    } else if (B->Size > SMBIOS_DT_LIMIT - sizeof (Terminator)) {
      Status = EFI_BUFFER_TOO_SMALL;
    } else {
      ZeroMem (Terminator, sizeof (Terminator));
      Terminator[0] = 127;
      Terminator[1] = 4;
      PutLe (Terminator + 2, Handle, 2);
      CopyMem (B->Data + B->Size, Terminator, sizeof (Terminator));
      B->Size += sizeof (Terminator);
    }
  }

  if (!EFI_ERROR (Status)) {
    Status = SmbiosDtValidate (B->Data, B->Size);
  }

  if (!EFI_ERROR (Status)) {
    *Data      = B->Data;
    *DataSize  = B->Size;
    Version[0] = (UINT8)Major;
    Version[1] = (UINT8)Minor;
    Version[2] = (UINT8)DocRev;
    B->Data    = NULL;
  }

Done:
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SmbiosDt: description rejected: %r\n", Status));
  }

  if (B != NULL) {
    if (B->Data != NULL) {
      FreePool (B->Data);
    }

    if (B->Records != NULL) {
      FreePool (B->Records);
    }

    FreePool (B);
  }

  if (Indices != NULL) {
    FreePool (Indices);
  }

  return Status;
}
