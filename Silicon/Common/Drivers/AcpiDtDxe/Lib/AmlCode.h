/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AML_CODE_H_
#define AML_CODE_H_

#include "AmlGen.h"

#define AML_MAX_ARGS    7
#define AML_MAX_LOCALS  8

VOID
AmlGenMethod (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     UINT8             ArgCount,
  IN     BOOLEAN           Serialized,
  IN     CONST AML_BUFFER  *Body
  );

VOID
AmlGenArg (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       Index
  );

VOID
AmlGenLocal (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       Index
  );

VOID
AmlGenNameRef (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path
  );

VOID
AmlGenReturn (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Value
  );

VOID
AmlGenIfElse (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Predicate,
  IN     CONST AML_BUFFER  *Then,
  IN     CONST AML_BUFFER  *Else  OPTIONAL
  );

VOID
AmlGenWhile (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Predicate,
  IN     CONST AML_BUFFER  *Body
  );

VOID
AmlGenEqual (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right
  );

VOID
AmlGenNotEqual (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right
  );

VOID
AmlGenAnd (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right,
  IN     CONST AML_BUFFER  *Target
  );

VOID
AmlGenOr (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Left,
  IN     CONST AML_BUFFER  *Right,
  IN     CONST AML_BUFFER  *Target
  );

VOID
AmlGenStore (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     CONST AML_BUFFER  *Target
  );

VOID
AmlGenIndex (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     CONST AML_BUFFER  *Index,
  IN     CONST AML_BUFFER  *Target
  );

VOID
AmlGenShiftRight (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Operand,
  IN     CONST AML_BUFFER  *Count,
  IN     CONST AML_BUFFER  *Target
  );

VOID
AmlGenNotify (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Object,
  IN     CONST AML_BUFFER  *Value
  );

VOID
AmlGenToInteger (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source
  );

VOID
AmlGenCreateDWordField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     UINT32            ByteIndex,
  IN     CONST CHAR8       *Name
  );

VOID
AmlGenCreateByteField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     UINT32            ByteIndex,
  IN     CONST CHAR8       *Name
  );

VOID
AmlGenCreateField (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source,
  IN     UINT32            BitIndex,
  IN     UINT32            NumBits,
  IN     CONST CHAR8       *Name
  );

VOID
AmlGenCurrentResources (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Resources
  );

VOID
AmlGenUuid (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Uuid
  );

typedef enum {
  AmlDsmReturnBuffer,
  AmlDsmReturnInteger,
  AmlDsmReturnPackage,
  AmlDsmReturnMethod,
  AmlDsmReturnString      // String object holding Method (e.g. an absolute namespace path)
} AML_DSM_RETURN_KIND;

typedef struct {
  UINT8                  FunctionIndex;
  AML_DSM_RETURN_KIND    Kind;
  CONST UINT8            *Bytes;
  UINTN                  Size;
  UINT64                 Value;
  CONST UINT32           *Integers;
  UINTN                  IntegerCount;
  CONST CHAR8            *Method;
} AML_DSM_FUNCTION;

VOID
AmlGenDsm (
  IN OUT AML_BUFFER              *Buffer,
  IN     CONST CHAR8             *Uuid,
  IN     CONST AML_DSM_FUNCTION  *Functions,
  IN     UINTN                   Count
  );

//
// A _DSM answering several UUIDs (e.g. the TPM's PPI and memory clear).
//
typedef struct {
  CONST CHAR8             *Uuid;
  CONST AML_DSM_FUNCTION  *Functions;
  UINTN                   Count;
} AML_DSM_SET;

VOID
AmlGenDsmSet (
  IN OUT AML_BUFFER         *Buffer,
  IN     CONST AML_DSM_SET  *Sets,
  IN     UINTN              Count
  );

//
// ControlDword is which DWORD of the capabilities buffer carries the bits
// being negotiated: the platform-wide _OSC puts them in the second, and the
// host bridge's in the third, behind a support field.
//
VOID
AmlGenOsc (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Uuid,
  IN     UINT64       Revision,
  IN     UINTN        ControlDword,
  IN     UINT32       GrantMask
  );

VOID
AmlGenOperationRegion (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Name,
  IN     UINT64       Address,
  IN     UINT32       Length
  );

VOID
AmlGenOperationRegionInSpace (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Name,
  IN     UINT8        Space,
  IN     UINT64       Offset,
  IN     UINT64       Length
  );

typedef struct {
  CONST CHAR8    *Name;
  UINT32         ByteOffset;
} AML_FIELD_ENTRY;

VOID
AmlGenField (
  IN OUT AML_BUFFER             *Buffer,
  IN     CONST CHAR8            *Region,
  IN     CONST AML_FIELD_ENTRY  *Entries,
  IN     UINTN                  Count
  );

#define AML_FIELD_ACCESS_NONE           0x00
#define AML_FIELD_ACCESS_BYTE           0x01
#define AML_FIELD_ACCESS_BUFFER         0x05
#define AML_FIELD_ATTRIB_RAW_BYTES      0x0E
#define AML_FIELD_LOCK                  0x10

typedef struct {
  CONST CHAR8    *Name;
  UINT32         Bits;
} AML_FIELD_UNIT;

VOID
AmlGenFieldUnits (
  IN OUT AML_BUFFER            *Buffer,
  IN     CONST CHAR8           *Region,
  IN     UINT8                 Flags,
  IN     CONST AML_FIELD_UNIT  *Units,
  IN     UINTN                 Count
  );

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
  );

VOID
AmlGenSleep (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT64      Milliseconds
  );

#endif // AML_CODE_H_
