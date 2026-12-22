/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AmlCode.h"
#include <IndustryStandard/AcpiAml.h>

#define AML_METHOD_ARG_COUNT_MASK  0x07
#define AML_METHOD_SERIALIZED      BIT3

#define AML_OSC_STATUS_UNRECOGNISED_UUID      BIT2
#define AML_OSC_STATUS_UNRECOGNISED_REVISION  BIT3
#define AML_OSC_STATUS_CAPABILITIES_MASKED    BIT4

#define AML_OSC_DWORD_STATUS  0

#define AML_OSC_STATUS_NAME   "CDW1"
#define AML_OSC_CONTROL_NAME  "CDWC"

#define AML_UUID_STRING_LENGTH  36
#define AML_UUID_BYTES          16

#define AML_CRS_BUFFER_NAME  "RBUF"

#define AML_FIELD_FLAGS_DWORD_PRESERVE  0x03
#define AML_FIELD_ENTRY_BITS            32
#define AML_REGION_SYSTEM_MEMORY        0x00

VOID
AmlGenMethod (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     UINT8             ArgCount,
  IN     BOOLEAN           Serialized,
  IN     CONST AML_BUFFER  *Body
  )
{
  AML_BUFFER Named;
  if (EFI_ERROR (Body->Status)) {
    Buffer->Status = Body->Status;
    return;
  }
  if (ArgCount > AML_MAX_ARGS) {
    Buffer->Status = EFI_INVALID_PARAMETER;
    return;
  }
  AmlBufferInit (&Named);
  AmlGenNameString (&Named, Path);
  AmlBufferAppendByte (
    &Named,
    (UINT8)((ArgCount & AML_METHOD_ARG_COUNT_MASK) | (Serialized ? AML_METHOD_SERIALIZED : 0))
  );
  AmlBufferAppend (&Named, Body->Data, Body->Size);
  if (EFI_ERROR (Named.Status)) {
    Buffer->Status = Named.Status;
    AmlBufferFree (&Named);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_METHOD_OP);
  AmlGenWritePkgLength (Buffer, Named.Size);
  AmlBufferAppend (Buffer, Named.Data, Named.Size);
  AmlBufferFree (&Named);
}

VOID
AmlGenArg (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       Index
  )
{
  if (Index >= AML_MAX_ARGS) {
    Buffer->Status = EFI_INVALID_PARAMETER;
    return;
  }
  AmlBufferAppendByte (Buffer, (UINT8)(AML_ARG0 + Index));
}

VOID
AmlGenLocal (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       Index
  )
{
  if (Index >= AML_MAX_LOCALS) {
    Buffer->Status = EFI_INVALID_PARAMETER;
    return;
  }
  AmlBufferAppendByte (Buffer, (UINT8)(AML_LOCAL0 + Index));
}

VOID
AmlGenNameRef (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path
  )
{
  AmlGenNameString (Buffer, Path);
}

VOID
AmlGenReturn (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Value
  )
{
  if (EFI_ERROR (Value->Status)) {
    Buffer->Status = Value->Status;
    return;
  }
  AmlBufferAppendByte (Buffer, AML_RETURN_OP);
  AmlBufferAppend (Buffer, Value->Data, Value->Size);
}

VOID
AmlGenIfElse (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Predicate,
  IN     CONST AML_BUFFER  *Then,
  IN     CONST AML_BUFFER  *Else  OPTIONAL
  )
{
  AML_BUFFER Package;
  if (EFI_ERROR (Predicate->Status) || EFI_ERROR (Then->Status)) {
    Buffer->Status = EFI_ERROR (Predicate->Status) ? Predicate->Status : Then->Status;
    return;
  }
  AmlBufferInit (&Package);
  AmlBufferAppend (&Package, Predicate->Data, Predicate->Size);
  AmlBufferAppend (&Package, Then->Data, Then->Size);
  if (EFI_ERROR (Package.Status)) {
    Buffer->Status = Package.Status;
    AmlBufferFree (&Package);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_IF_OP);
  AmlGenWritePkgLength (Buffer, Package.Size);
  AmlBufferAppend (Buffer, Package.Data, Package.Size);
  AmlBufferFree (&Package);
  if (Else && (Else->Size != 0)) {
    if (EFI_ERROR (Else->Status)) {
      Buffer->Status = Else->Status;
      return;
    }
    AmlBufferAppendByte (Buffer, AML_ELSE_OP);
    AmlGenWritePkgLength (Buffer, Else->Size);
    AmlBufferAppend (Buffer, Else->Data, Else->Size);
  }
}

VOID
AmlGenWhile (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Predicate,
  IN     CONST AML_BUFFER  *Body
  )
{
  AML_BUFFER Package;
  if (EFI_ERROR (Predicate->Status) || EFI_ERROR (Body->Status)) {
    Buffer->Status = EFI_ERROR (Predicate->Status) ? Predicate->Status : Body->Status;
    return;
  }
  AmlBufferInit (&Package);
  AmlBufferAppend (&Package, Predicate->Data, Predicate->Size);
  AmlBufferAppend (&Package, Body->Data, Body->Size);
  if (EFI_ERROR (Package.Status)) {
    Buffer->Status = Package.Status;
    AmlBufferFree (&Package);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_WHILE_OP);
  AmlGenWritePkgLength (Buffer, Package.Size);
  AmlBufferAppend (Buffer, Package.Data, Package.Size);
  AmlBufferFree (&Package);
}

STATIC
VOID
AmlGenBinary (
  IN OUT AML_BUFFER        *Buffer,
  IN     UINT8             Opcode,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right
  )
{
  if (EFI_ERROR (Left->Status) || EFI_ERROR (Right->Status)) {
    Buffer->Status = EFI_ERROR (Left->Status) ? Left->Status : Right->Status;
    return;
  }
  AmlBufferAppendByte (Buffer, Opcode);
  AmlBufferAppend (Buffer, Left->Data, Left->Size);
  AmlBufferAppend (Buffer, Right->Data, Right->Size);
}

VOID
AmlGenEqual (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right
  )
{
  AmlGenBinary (Buffer, AML_LEQUAL_OP, Left, Right);
}

VOID
AmlGenNotEqual (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right
  )
{
  AmlBufferAppendByte (Buffer, AML_LNOT_OP);
  AmlGenEqual (Buffer, Left, Right);
}

STATIC
VOID
AmlGenBinaryTarget (
  IN OUT AML_BUFFER        *Buffer,
  IN     UINT8             Opcode,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right,
  IN     CONST AML_BUFFER  *Target
  )
{
  if (EFI_ERROR (Target->Status)) {
    Buffer->Status = Target->Status;
    return;
  }
  AmlGenBinary (Buffer, Opcode, Left, Right);
  AmlBufferAppend (Buffer, Target->Data, Target->Size);
}

VOID
AmlGenAnd (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right,
  IN     CONST AML_BUFFER  *Target
  )
{
  AmlGenBinaryTarget (Buffer, AML_AND_OP, Left, Right, Target);
}

VOID
AmlGenIndex (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     CONST AML_BUFFER  *Index,
  IN     CONST AML_BUFFER  *Target
  )
{
  AmlGenBinaryTarget (Buffer, AML_INDEX_OP, Source, Index, Target);
}

VOID
AmlGenShiftRight (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Operand,
  IN     CONST AML_BUFFER  *Count,
  IN     CONST AML_BUFFER  *Target
  )
{
  AmlGenBinaryTarget (Buffer, AML_SHIFT_RIGHT_OP, Operand, Count, Target);
}

VOID
AmlGenNotify (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Object,
  IN     CONST AML_BUFFER  *Value
  )
{
  AmlGenBinary (Buffer, AML_NOTIFY_OP, Object, Value);
}

VOID
AmlGenOr (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right,
  IN     CONST AML_BUFFER  *Target
  )
{
  AmlGenBinaryTarget (Buffer, AML_OR_OP, Left, Right, Target);
}

VOID
AmlGenStore (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     CONST AML_BUFFER  *Target
  )
{
  AmlGenBinary (Buffer, AML_STORE_OP, Source, Target);
}

VOID
AmlGenToInteger (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source
  )
{
  if (EFI_ERROR (Source->Status)) {
    Buffer->Status = Source->Status;
    return;
  }
  AmlBufferAppendByte (Buffer, AML_TO_INTEGER_OP);
  AmlBufferAppend (Buffer, Source->Data, Source->Size);
  AmlBufferAppendByte (Buffer, AML_ZERO_OP);
}

VOID
AmlGenCreateDWordField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     UINT32            ByteIndex,
  IN     CONST CHAR8       *Name
  )
{
  if (EFI_ERROR (Source->Status)) {
    Buffer->Status = Source->Status;
    return;
  }
  AmlBufferAppendByte (Buffer, AML_CREATE_DWORD_FIELD_OP);
  AmlBufferAppend (Buffer, Source->Data, Source->Size);
  AmlGenInteger (Buffer, ByteIndex);
  AmlGenNameString (Buffer, Name);
}

VOID
AmlGenCreateByteField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     UINT32            ByteIndex,
  IN     CONST CHAR8       *Name
  )
{
  if (EFI_ERROR (Source->Status)) {
    Buffer->Status = Source->Status;
    return;
  }
  AmlBufferAppendByte (Buffer, AML_CREATE_BYTE_FIELD_OP);
  AmlBufferAppend (Buffer, Source->Data, Source->Size);
  AmlGenInteger (Buffer, ByteIndex);
  AmlGenNameString (Buffer, Name);
}

VOID
AmlGenCreateField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     UINT32            BitIndex,
  IN     UINT32            NumBits,
  IN     CONST CHAR8       *Name
  )
{
  if (EFI_ERROR (Source->Status)) {
    Buffer->Status = Source->Status;
    return;
  }
  AmlBufferAppendByte (Buffer, AML_EXT_OP);
  AmlBufferAppendByte (Buffer, AML_EXT_CREATE_FIELD_OP);
  AmlBufferAppend (Buffer, Source->Data, Source->Size);
  AmlGenInteger (Buffer, BitIndex);
  AmlGenInteger (Buffer, NumBits);
  AmlGenNameString (Buffer, Name);
}

VOID
AmlGenCurrentResources (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Resources
  )
{
  AML_BUFFER Body, Value;
  AmlBufferInit (&Body);
  AmlGenNameResourceTemplate (&Body, AML_CRS_BUFFER_NAME, Resources);
  AmlBufferInit (&Value);
  AmlGenNameRef (&Value, AML_CRS_BUFFER_NAME);
  AmlGenReturn (&Body, &Value);
  AmlBufferFree (&Value);
  AmlGenMethod (Buffer, "_CRS", 0, FALSE, &Body);
  AmlBufferFree (&Body);
}

STATIC
INT32
AmlHexValue (
  IN CHAR8  Digit
  )
{
  if ((Digit >= '0') && (Digit <= '9')) return Digit - '0';
  if ((Digit >= 'a') && (Digit <= 'f')) return (Digit - 'a') + 10;
  if ((Digit >= 'A') && (Digit <= 'F')) return (Digit - 'A') + 10;
  return -1;
}

VOID
AmlGenUuid (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Uuid
  )
{
  UINT8 Raw[AML_UUID_BYTES], Bytes[AML_UUID_BYTES];
  UINTN Index, Digit = 0;
  INT32 High, Low;
  if (AsciiStrLen (Uuid) != AML_UUID_STRING_LENGTH) {
    Buffer->Status = EFI_INVALID_PARAMETER;
    return;
  }
  for (Index = 0; Index < AML_UUID_BYTES; Index++) {
    while (Uuid[Digit] == '-') Digit++;
    High = AmlHexValue (Uuid[Digit]);
    Low = AmlHexValue (Uuid[Digit + 1]);
    if ((High < 0) || (Low < 0)) {
      Buffer->Status = EFI_INVALID_PARAMETER;
      return;
    }
    Raw[Index] = (UINT8)((High << 4) | Low);
    Digit += 2;
  }
  /* The first three groups are little-endian numbers, the last two byte strings. */
  Bytes[0] = Raw[3];
  Bytes[1] = Raw[2];
  Bytes[2] = Raw[1];
  Bytes[3] = Raw[0];
  Bytes[4] = Raw[5];
  Bytes[5] = Raw[4];
  Bytes[6] = Raw[7];
  Bytes[7] = Raw[6];
  CopyMem (&Bytes[8], &Raw[8], AML_UUID_BYTES - 8);
  AmlGenBufferValue (Buffer, Bytes, sizeof (Bytes));
}

//
// One "If (Arg0 == ToUUID (Uuid)) { If (Arg2 == n) { Return (...) } ... }"
// block of a _DSM body.
//
STATIC
VOID
AmlGenDsmUuid (
  IN OUT AML_BUFFER              *Body,
  IN     CONST CHAR8             *Uuid,
  IN     CONST AML_DSM_FUNCTION  *Functions,
  IN     UINTN                   Count
  )
{
  AML_BUFFER Matched, Predicate, Value, Scratch, Index, Statement;
  UINTN Function;
  AmlBufferInit (&Matched);
  for (Function = 0; Function < Count; Function++) {
    AmlBufferInit (&Index);
    AmlBufferInit (&Scratch);
    AmlGenArg (&Scratch, 2);
    AmlGenToInteger (&Index, &Scratch);
    AmlBufferFree (&Scratch);
    AmlBufferInit (&Scratch);
    AmlGenInteger (&Scratch, Functions[Function].FunctionIndex);
    AmlBufferInit (&Predicate);
    AmlGenEqual (&Predicate, &Index, &Scratch);
    AmlBufferFree (&Index);
    AmlBufferFree (&Scratch);
    AmlBufferInit (&Value);
    if (Functions[Function].Kind == AmlDsmReturnBuffer) {
      AmlGenBufferValue (&Value, Functions[Function].Bytes, Functions[Function].Size);
    } else if (Functions[Function].Kind == AmlDsmReturnMethod) {
      AmlGenNameRef (&Value, Functions[Function].Method);
    } else if (Functions[Function].Kind == AmlDsmReturnString) {
      AmlGenString (&Value, Functions[Function].Method);
    } else if (Functions[Function].Kind == AmlDsmReturnPackage) {
      UINTN Element;
      AmlBufferInit (&Scratch);
      for (Element = 0; Element < Functions[Function].IntegerCount; Element++) {
        AmlGenInteger (&Scratch, Functions[Function].Integers[Element]);
      }
      AmlGenPackage (&Value, Functions[Function].IntegerCount, &Scratch);
      AmlBufferFree (&Scratch);
    } else {
      AmlGenInteger (&Value, Functions[Function].Value);
    }
    AmlBufferInit (&Statement);
    AmlGenReturn (&Statement, &Value);
    AmlBufferFree (&Value);
    AmlGenIfElse (&Matched, &Predicate, &Statement, NULL);
    AmlBufferFree (&Predicate);
    AmlBufferFree (&Statement);
  }
  AmlBufferInit (&Predicate);
  AmlBufferInit (&Index);
  AmlBufferInit (&Scratch);
  AmlGenArg (&Index, 0);
  AmlGenUuid (&Scratch, Uuid);
  AmlGenEqual (&Predicate, &Index, &Scratch);
  AmlBufferFree (&Index);
  AmlBufferFree (&Scratch);
  AmlGenIfElse (Body, &Predicate, &Matched, NULL);
  AmlBufferFree (&Predicate);
  AmlBufferFree (&Matched);
}

VOID
AmlGenDsmSet (
  IN OUT AML_BUFFER         *Buffer,
  IN     CONST AML_DSM_SET  *Sets,
  IN     UINTN              Count
  )
{
  STATIC CONST UINT8 Unsupported[] = { 0x00 };
  AML_BUFFER Body, Value;
  UINTN Set;
  AmlBufferInit (&Body);
  for (Set = 0; Set < Count; Set++) {
    AmlGenDsmUuid (&Body, Sets[Set].Uuid, Sets[Set].Functions, Sets[Set].Count);
  }
  AmlBufferInit (&Value);
  AmlGenBufferValue (&Value, Unsupported, sizeof (Unsupported));
  AmlGenReturn (&Body, &Value);
  AmlBufferFree (&Value);
  AmlGenMethod (Buffer, "_DSM", 4, TRUE, &Body);
  AmlBufferFree (&Body);
}

VOID
AmlGenDsm (
  IN OUT AML_BUFFER              *Buffer,
  IN     CONST CHAR8             *Uuid,
  IN     CONST AML_DSM_FUNCTION  *Functions,
  IN     UINTN                   Count
  )
{
  AML_DSM_SET Set = { .Uuid = Uuid, .Functions = Functions, .Count = Count };
  AmlGenDsmSet (Buffer, &Set, 1);
}

STATIC
VOID
AmlGenOrIntoName (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Name,
  IN     UINT64       Bits
  )
{
  AML_BUFFER Left, Right, Target;
  AmlBufferInit (&Left);
  AmlBufferInit (&Right);
  AmlBufferInit (&Target);
  AmlGenNameRef (&Left, Name);
  AmlGenInteger (&Right, Bits);
  AmlGenNameRef (&Target, Name);
  AmlGenOr (Buffer, &Left, &Right, &Target);
  AmlBufferFree (&Left);
  AmlBufferFree (&Right);
  AmlBufferFree (&Target);
}

VOID
AmlGenOsc (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Uuid,
  IN     UINT64       Revision,
  IN     UINTN        ControlDword,
  IN     UINT32       GrantMask
  )
{
  AML_BUFFER Body, Matched, Predicate, Statement, Left, Right, Target;
  AmlBufferInit (&Body);
  AmlBufferInit (&Matched);
  AmlBufferInit (&Left);
  AmlGenArg (&Left, 3);
  AmlGenCreateDWordField (&Body, &Left, AML_OSC_DWORD_STATUS, AML_OSC_STATUS_NAME);
  AmlGenCreateDWordField (&Matched, &Left, ControlDword * sizeof (UINT32), AML_OSC_CONTROL_NAME);
  AmlBufferFree (&Left);
  AmlBufferInit (&Left);
  AmlBufferInit (&Target);
  AmlGenNameRef (&Left, AML_OSC_CONTROL_NAME);
  AmlGenLocal (&Target, 0);
  AmlGenStore (&Matched, &Left, &Target);
  AmlBufferFree (&Left);
  AmlBufferFree (&Target);
  AmlBufferInit (&Left);
  AmlBufferInit (&Right);
  AmlBufferInit (&Target);
  AmlGenNameRef (&Left, AML_OSC_CONTROL_NAME);
  AmlGenInteger (&Right, GrantMask);
  AmlGenNameRef (&Target, AML_OSC_CONTROL_NAME);
  AmlGenAnd (&Matched, &Left, &Right, &Target);
  AmlBufferFree (&Left);
  AmlBufferFree (&Right);
  AmlBufferFree (&Target);
  AmlBufferInit (&Left);
  AmlBufferInit (&Right);
  AmlBufferInit (&Predicate);
  AmlGenArg (&Left, 1);
  AmlGenInteger (&Right, Revision);
  AmlGenNotEqual (&Predicate, &Left, &Right);
  AmlBufferFree (&Left);
  AmlBufferFree (&Right);
  AmlBufferInit (&Statement);
  AmlGenOrIntoName (&Statement, AML_OSC_STATUS_NAME, AML_OSC_STATUS_UNRECOGNISED_REVISION);
  AmlGenIfElse (&Matched, &Predicate, &Statement, NULL);
  AmlBufferFree (&Predicate);
  AmlBufferFree (&Statement);
  AmlBufferInit (&Left);
  AmlBufferInit (&Right);
  AmlBufferInit (&Predicate);
  AmlGenLocal (&Left, 0);
  AmlGenNameRef (&Right, AML_OSC_CONTROL_NAME);
  AmlGenNotEqual (&Predicate, &Left, &Right);
  AmlBufferFree (&Left);
  AmlBufferFree (&Right);
  AmlBufferInit (&Statement);
  AmlGenOrIntoName (&Statement, AML_OSC_STATUS_NAME, AML_OSC_STATUS_CAPABILITIES_MASKED);
  AmlGenIfElse (&Matched, &Predicate, &Statement, NULL);
  AmlBufferFree (&Predicate);
  AmlBufferFree (&Statement);
  AmlBufferInit (&Left);
  AmlGenArg (&Left, 3);
  AmlGenReturn (&Matched, &Left);
  AmlBufferFree (&Left);
  AmlBufferInit (&Left);
  AmlBufferInit (&Right);
  AmlBufferInit (&Predicate);
  AmlGenArg (&Left, 0);
  AmlGenUuid (&Right, Uuid);
  AmlGenEqual (&Predicate, &Left, &Right);
  AmlBufferFree (&Left);
  AmlBufferFree (&Right);
  AmlGenIfElse (&Body, &Predicate, &Matched, NULL);
  AmlBufferFree (&Predicate);
  AmlBufferFree (&Matched);
  AmlGenOrIntoName (&Body, AML_OSC_STATUS_NAME, AML_OSC_STATUS_UNRECOGNISED_UUID);
  AmlBufferInit (&Left);
  AmlGenArg (&Left, 3);
  AmlGenReturn (&Body, &Left);
  AmlBufferFree (&Left);
  AmlGenMethod (Buffer, "_OSC", 4, TRUE, &Body);
  AmlBufferFree (&Body);
}

VOID
AmlGenOperationRegionInSpace (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Name,
  IN     UINT8        Space,
  IN     UINT64       Offset,
  IN     UINT64       Length
  )
{
  AmlBufferAppendByte (Buffer, AML_EXT_OP);
  AmlBufferAppendByte (Buffer, AML_EXT_REGION_OP);
  AmlGenNameString (Buffer, Name);
  AmlBufferAppendByte (Buffer, Space);
  AmlGenInteger (Buffer, Offset);
  AmlGenInteger (Buffer, Length);
}

VOID
AmlGenOperationRegion (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Name,
  IN     UINT64       Address,
  IN     UINT32       Length
  )
{
  AmlGenOperationRegionInSpace (Buffer, Name, AML_REGION_SYSTEM_MEMORY, Address, Length);
}

VOID
AmlGenField (
  IN OUT AML_BUFFER             *Buffer,
  IN     CONST CHAR8            *Region,
  IN     CONST AML_FIELD_ENTRY  *Entries,
  IN     UINTN                  Count
  )
{
  AML_BUFFER List;
  UINT32 Position = 0, Gap;
  UINTN Index;
  AmlBufferInit (&List);
  AmlGenNameString (&List, Region);
  AmlBufferAppendByte (&List, AML_FIELD_FLAGS_DWORD_PRESERVE);
  for (Index = 0; Index < Count; Index++) {
    if ((Entries[Index].ByteOffset * 8) < Position) {
      Buffer->Status = EFI_INVALID_PARAMETER;
      AmlBufferFree (&List);
      return;
    }
    Gap = (Entries[Index].ByteOffset * 8) - Position;
    if (Gap != 0) {
      AmlBufferAppendByte (&List, AML_FIELD_RESERVED_OP);
      AmlGenWriteFieldLength (&List, Gap);
    }
    AmlGenNameString (&List, Entries[Index].Name);
    AmlGenWriteFieldLength (&List, AML_FIELD_ENTRY_BITS);
    Position = (Entries[Index].ByteOffset * 8) + AML_FIELD_ENTRY_BITS;
  }
  if (EFI_ERROR (List.Status)) {
    Buffer->Status = List.Status;
    AmlBufferFree (&List);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_EXT_OP);
  AmlBufferAppendByte (Buffer, AML_EXT_FIELD_OP);
  AmlGenWritePkgLength (Buffer, List.Size);
  AmlBufferAppend (Buffer, List.Data, List.Size);
  AmlBufferFree (&List);
}

VOID
AmlGenFieldUnits (
  IN OUT AML_BUFFER            *Buffer,
  IN     CONST CHAR8           *Region,
  IN     UINT8                 Flags,
  IN     CONST AML_FIELD_UNIT  *Units,
  IN     UINTN                 Count
  )
{
  AML_BUFFER List;
  UINTN Index;
  AmlBufferInit (&List);
  AmlGenNameString (&List, Region);
  AmlBufferAppendByte (&List, Flags);
  for (Index = 0; Index < Count; Index++) {
    AmlGenNameString (&List, Units[Index].Name);
    AmlGenWriteFieldLength (&List, Units[Index].Bits);
  }
  if (EFI_ERROR (List.Status)) {
    Buffer->Status = List.Status;
    AmlBufferFree (&List);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_EXT_OP);
  AmlBufferAppendByte (Buffer, AML_EXT_FIELD_OP);
  AmlGenWritePkgLength (Buffer, List.Size);
  AmlBufferAppend (Buffer, List.Data, List.Size);
  AmlBufferFree (&List);
}

VOID
AmlGenConnectionField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Region,
  IN     UINT8             Flags,
  IN     CONST AML_BUFFER  *Connection,
  IN     UINT8             AccessType,
  IN     UINT8             AccessAttrib,
  IN     UINT8             AccessLength,
  IN     CONST CHAR8       *Name,
  IN     UINTN             Bits
  )
{
  AML_BUFFER List;
  if (EFI_ERROR (Connection->Status)) {
    Buffer->Status = Connection->Status;
    return;
  }
  AmlBufferInit (&List);
  AmlGenNameString (&List, Region);
  AmlBufferAppendByte (&List, Flags);
  AmlBufferAppendByte (&List, AML_FIELD_CONNECTION_OP);
  AmlGenBufferValue (&List, Connection->Data, Connection->Size);
  if (AccessType != AML_FIELD_ACCESS_NONE) {
    AmlBufferAppendByte (&List, AML_FIELD_EXT_ACCESS_OP);
    AmlBufferAppendByte (&List, AccessType);
    AmlBufferAppendByte (&List, AccessAttrib);
    AmlBufferAppendByte (&List, AccessLength);
  }
  AmlGenNameString (&List, Name);
  AmlGenWriteFieldLength (&List, Bits);
  if (EFI_ERROR (List.Status)) {
    Buffer->Status = List.Status;
    AmlBufferFree (&List);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_EXT_OP);
  AmlBufferAppendByte (Buffer, AML_EXT_FIELD_OP);
  AmlGenWritePkgLength (Buffer, List.Size);
  AmlBufferAppend (Buffer, List.Data, List.Size);
  AmlBufferFree (&List);
}

VOID
AmlGenSleep (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT64      Milliseconds
  )
{
  AmlBufferAppendByte (Buffer, AML_EXT_OP);
  AmlBufferAppendByte (Buffer, AML_EXT_SLEEP_OP);
  AmlGenInteger (Buffer, Milliseconds);
}
