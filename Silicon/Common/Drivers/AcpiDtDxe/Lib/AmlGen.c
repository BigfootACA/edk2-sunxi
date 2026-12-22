/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AmlGen.h"
#include <IndustryStandard/AcpiAml.h>

#define AML_RD_WORD_SPACE      0x88
#define AML_RD_MEMORY32_FIXED  0x86
#define AML_RD_QWORD_SPACE     0x8A
#define AML_RD_INTERRUPT       0x89
#define AML_RD_REGISTER        0x82
#define AML_RD_END_TAG         0x79

#define AML_RD_GPIO_CONNECTION   0x8C
#define AML_RD_GPIO_REVISION     0x01
#define AML_RD_GPIO_TYPE_IO      0x01
#define AML_RD_GPIO_TYPE_INT     0x00
#define AML_RD_GPIO_PULL_NONE    0x03
#define AML_RD_GPIO_CONSUMER         BIT0
#define AML_RD_GPIO_IO_UNRESTRICTED  0x0000
#define AML_RD_GPIO_IO_INPUT_ONLY    0x0001
#define AML_RD_GPIO_IO_OUTPUT_ONLY   0x0002
#define AML_RD_GPIO_IO_SHARED        0x0008   // bit 3: Shared (0: Exclusive)
//
// The descriptor's length field counts everything after itself, so the tag
// byte and the two length bytes do not.
//
#define AML_RD_GPIO_LENGTH_BIAS  3
#define AML_RD_GPIO_HEADER_SIZE  23

#define AML_RD_SERIAL_BUS_REVISION      0x01
#define AML_RD_SERIAL_BUS_I2C_REVISION  0x01
#define AML_RD_SERIAL_BUS_SPI_REVISION  0x01
#define AML_RD_SERIAL_BUS_UART_REVISION 0x01
#define AML_RD_SERIAL_BUS_CONSUMER      BIT1

#define AML_NAME_SEG_LENGTH  4
#define AML_BUFFER_CHUNK     SIZE_1KB

VOID
AmlBufferInit (
  OUT AML_BUFFER  *Buffer
  )
{
  ZeroMem (Buffer, sizeof (*Buffer));
  Buffer->Status = EFI_SUCCESS;
}

VOID
AmlBufferFree (
  IN OUT AML_BUFFER  *Buffer
  )
{
  if (Buffer->Data) FreePool (Buffer->Data);
  AmlBufferInit (Buffer);
}

VOID
AmlBufferAppend (
  IN OUT AML_BUFFER  *Buffer,
  IN     CONST VOID  *Data,
  IN     UINTN       Size
  )
{
  UINTN Wanted;
  UINT8 *Grown;
  if (EFI_ERROR (Buffer->Status) || (Size == 0)) return;
  if (Buffer->Size + Size > Buffer->Capacity) {
    Wanted = ALIGN_VALUE (Buffer->Size + Size, AML_BUFFER_CHUNK);
    if (!(Grown = ReallocatePool (Buffer->Capacity, Wanted, Buffer->Data))) {
      Buffer->Status = EFI_OUT_OF_RESOURCES;
      return;
    }
    Buffer->Data = Grown;
    Buffer->Capacity = Wanted;
  }
  CopyMem (Buffer->Data + Buffer->Size, Data, Size);
  Buffer->Size += Size;
}

VOID
AmlBufferAppendByte (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       Byte
  )
{
  AmlBufferAppend (Buffer, &Byte, sizeof (Byte));
}

VOID
AmlBufferAppendBuffer (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source
  )
{
  if (EFI_ERROR (Source->Status)) {
    Buffer->Status = Source->Status;
    return;
  }
  AmlBufferAppend (Buffer, Source->Data, Source->Size);
}

STATIC
UINTN
AmlPkgLengthBytes (
  IN UINTN  Payload
  )
{
  UINTN Width, Limit;
  for (Width = 1; Width <= 4; Width++) {
    Limit = (Width == 1) ? 0x3F : (((UINTN)1 << (4 + (8 * (Width - 1)))) - 1);
    if (Payload + Width <= Limit) return Width;
  }
  return 0;
}

VOID
AmlGenWritePkgLength (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINTN       Payload
  )
{
  UINTN Total, Index;
  UINTN Width = AmlPkgLengthBytes (Payload);
  if (Width == 0) {
    Buffer->Status = EFI_BAD_BUFFER_SIZE;
    return;
  }
  Total = Payload + Width;
  if (Width == 1) {
    AmlBufferAppendByte (Buffer, (UINT8)Total);
    return;
  }
  AmlBufferAppendByte (Buffer, (UINT8)(((Width - 1) << 6) | (Total & 0x0F)));
  for (Index = 1; Index < Width; Index++)
    AmlBufferAppendByte (Buffer, (UINT8)((Total >> (4 + (8 * (Index - 1)))) & 0xFF));
}

//
// A field element's length is written in the PkgLength *form* but is a plain
// bit count: unlike a real package length it does not count the bytes that
// carry it.  Adding them makes every field a few bits too wide and every gap
// a few bits too long, which walks the whole field list off its registers.
//
VOID
AmlGenWriteFieldLength (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINTN       Bits
  )
{
  UINTN Width, Index;
  if (Bits <= 0x3F) {
    AmlBufferAppendByte (Buffer, (UINT8)Bits);
    return;
  }
  for (Width = 2; Width <= 4; Width++)
    if (Bits < ((UINTN)1 << (4 + (8 * (Width - 1))))) break;
  if (Width > 4) {
    Buffer->Status = EFI_BAD_BUFFER_SIZE;
    return;
  }
  AmlBufferAppendByte (Buffer, (UINT8)(((Width - 1) << 6) | (Bits & 0x0F)));
  for (Index = 1; Index < Width; Index++)
    AmlBufferAppendByte (Buffer, (UINT8)((Bits >> (4 + (8 * (Index - 1)))) & 0xFF));
}

VOID
AmlGenInteger (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT64      Value
  )
{
  if (Value == 0) {
    AmlBufferAppendByte (Buffer, AML_ZERO_OP);
  } else if (Value == 1) {
    AmlBufferAppendByte (Buffer, AML_ONE_OP);
  } else if (Value <= MAX_UINT8) {
    AmlBufferAppendByte (Buffer, AML_BYTE_PREFIX);
    AmlBufferAppendByte (Buffer, (UINT8)Value);
  } else if (Value <= MAX_UINT16) {
    AmlBufferAppendByte (Buffer, AML_WORD_PREFIX);
    AmlBufferAppend (Buffer, &Value, sizeof (UINT16));
  } else if (Value <= MAX_UINT32) {
    AmlBufferAppendByte (Buffer, AML_DWORD_PREFIX);
    AmlBufferAppend (Buffer, &Value, sizeof (UINT32));
  } else {
    AmlBufferAppendByte (Buffer, AML_QWORD_PREFIX);
    AmlBufferAppend (Buffer, &Value, sizeof (UINT64));
  }
}

STATIC
UINTN
AmlWriteNameSeg (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path
  )
{
  CHAR8 Seg[AML_NAME_SEG_LENGTH];
  UINTN Index;
  for (Index = 0; Index < AML_NAME_SEG_LENGTH; Index++)
    Seg[Index] = ((Path[Index] != '\0') && (Path[Index] != '.')) ? Path[Index] : '_';
  for (Index = 0; (Index < AML_NAME_SEG_LENGTH) && (Path[Index] != '\0'); Index++)
    if (Path[Index] == '.') break;
  if ((Index == AML_NAME_SEG_LENGTH) && (Path[Index] != '\0') && (Path[Index] != '.')) {
    Buffer->Status = EFI_INVALID_PARAMETER;
    return Index;
  }
  AmlBufferAppend (Buffer, Seg, sizeof (Seg));
  return Index;
}

VOID
AmlGenNameString (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path
  )
{
  CONST CHAR8 *Walk;
  UINTN Segments = 0, Index;
  if (*Path == '\\') {
    AmlBufferAppendByte (Buffer, AML_ROOT_CHAR);
    Path++;
  }
  while (*Path == '^') {
    AmlBufferAppendByte (Buffer, AML_PARENT_PREFIX_CHAR);
    Path++;
  }
  if (*Path != '\0') {
    Segments = 1;
    for (Walk = Path; *Walk != '\0'; Walk++)
      if (*Walk == '.') Segments++;
  }
  if (Segments == 0) {
    AmlBufferAppendByte (Buffer, AML_ZERO_OP);
    return;
  }
  if (Segments == 2) {
    AmlBufferAppendByte (Buffer, AML_DUAL_NAME_PREFIX);
  } else if (Segments > 2) {
    AmlBufferAppendByte (Buffer, AML_MULTI_NAME_PREFIX);
    AmlBufferAppendByte (Buffer, (UINT8)Segments);
  }
  for (Index = 0; Index < Segments; Index++) {
    Path += AmlWriteNameSeg (Buffer, Path);
    if (*Path == '.') Path++;
  }
}

STATIC
VOID
AmlGenNameHeader (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path
  )
{
  AmlBufferAppendByte (Buffer, AML_NAME_OP);
  AmlGenNameString (Buffer, Path);
}

VOID
AmlGenNameInteger (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     UINT64       Value
  )
{
  AmlGenNameHeader (Buffer, Path);
  AmlGenInteger (Buffer, Value);
}

VOID
AmlGenNameQWord (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     UINT64       Value
  )
{
  AmlGenNameHeader (Buffer, Path);
  AmlBufferAppendByte (Buffer, AML_QWORD_PREFIX);
  AmlBufferAppend (Buffer, &Value, sizeof (UINT64));
}

VOID
AmlGenNameBuffer (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Value
  )
{
  AmlGenNameHeader (Buffer, Path);
  AmlBufferAppendBuffer (Buffer, Value);
}

VOID
AmlGenNameString8 (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     CONST CHAR8  *Value
  )
{
  AmlGenNameHeader (Buffer, Path);
  AmlBufferAppendByte (Buffer, AML_STRING_PREFIX);
  AmlBufferAppend (Buffer, Value, AsciiStrSize (Value));
}

VOID
AmlGenBufferValue (
  IN OUT AML_BUFFER  *Buffer,
  IN     CONST VOID  *Bytes,
  IN     UINTN       Size
  )
{
  AML_BUFFER Body;
  AmlBufferInit (&Body);
  AmlGenInteger (&Body, Size);
  AmlBufferAppend (&Body, Bytes, Size);
  if (EFI_ERROR (Body.Status)) {
    Buffer->Status = Body.Status;
    AmlBufferFree (&Body);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_BUFFER_OP);
  AmlGenWritePkgLength (Buffer, Body.Size);
  AmlBufferAppend (Buffer, Body.Data, Body.Size);
  AmlBufferFree (&Body);
}

VOID
AmlGenPackage (
  IN OUT AML_BUFFER        *Buffer,
  IN     UINTN             Count,
  IN     CONST AML_BUFFER  *Elements
  )
{
  AML_BUFFER Body;
  if (EFI_ERROR (Elements->Status)) {
    Buffer->Status = Elements->Status;
    return;
  }
  AmlBufferInit (&Body);
  if (Count <= MAX_UINT8) {
    AmlBufferAppendByte (&Body, (UINT8)Count);
  } else {
    AmlGenInteger (&Body, Count);
  }
  AmlBufferAppend (&Body, Elements->Data, Elements->Size);
  if (EFI_ERROR (Body.Status)) {
    Buffer->Status = Body.Status;
    AmlBufferFree (&Body);
    return;
  }
  AmlBufferAppendByte (Buffer, (Count <= MAX_UINT8) ? AML_PACKAGE_OP : AML_VAR_PACKAGE_OP);
  AmlGenWritePkgLength (Buffer, Body.Size);
  AmlBufferAppend (Buffer, Body.Data, Body.Size);
  AmlBufferFree (&Body);
}

VOID
AmlGenNameUnicode (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     CONST CHAR8  *Value
  )
{
  CHAR16 *Wide;
  UINTN Index;
  UINTN Count = AsciiStrLen (Value) + 1;
  if (!(Wide = AllocateZeroPool (Count * sizeof (CHAR16)))) {
    Buffer->Status = EFI_OUT_OF_RESOURCES;
    return;
  }
  for (Index = 0; Index < Count; Index++) Wide[Index] = (CHAR16)Value[Index];
  AmlGenNameHeader (Buffer, Path);
  AmlGenBufferValue (Buffer, Wide, Count * sizeof (CHAR16));
  FreePool (Wide);
}

VOID
AmlGenNameResourceTemplate (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Resources
  )
{
  AML_BUFFER Body;
  if (EFI_ERROR (Resources->Status)) {
    Buffer->Status = Resources->Status;
    return;
  }
  AmlBufferInit (&Body);
  AmlBufferAppend (&Body, Resources->Data, Resources->Size);
  AmlBufferAppendByte (&Body, AML_RD_END_TAG);
  AmlBufferAppendByte (&Body, 0);
  if (EFI_ERROR (Body.Status)) {
    Buffer->Status = Body.Status;
    AmlBufferFree (&Body);
    return;
  }
  AmlGenNameHeader (Buffer, Path);
  AmlGenBufferValue (Buffer, Body.Data, Body.Size);
  AmlBufferFree (&Body);
}

VOID
AmlGenString (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Value
  )
{
  AmlBufferAppendByte (Buffer, AML_STRING_PREFIX);
  AmlBufferAppend (Buffer, Value, AsciiStrSize (Value));
}

VOID
AmlGenResourceTemplateValue (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Resources
  )
{
  AML_BUFFER Body;
  if (EFI_ERROR (Resources->Status)) {
    Buffer->Status = Resources->Status;
    return;
  }
  AmlBufferInit (&Body);
  AmlBufferAppend (&Body, Resources->Data, Resources->Size);
  AmlBufferAppendByte (&Body, AML_RD_END_TAG);
  AmlBufferAppendByte (&Body, 0);
  if (EFI_ERROR (Body.Status)) {
    Buffer->Status = Body.Status;
    AmlBufferFree (&Body);
    return;
  }
  AmlGenBufferValue (Buffer, Body.Data, Body.Size);
  AmlBufferFree (&Body);
}

VOID
AmlGenRdRegister (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       SpaceId,
  IN     UINT8       BitWidth,
  IN     UINT8       BitOffset,
  IN     UINT64      Address,
  IN     UINT8       AccessSize
  )
{
  UINT16 Payload = 4 + sizeof (UINT64);
  AmlBufferAppendByte (Buffer, AML_RD_REGISTER);
  AmlBufferAppend (Buffer, &Payload, sizeof (Payload));
  AmlBufferAppendByte (Buffer, SpaceId);
  AmlBufferAppendByte (Buffer, BitWidth);
  AmlBufferAppendByte (Buffer, BitOffset);
  AmlBufferAppendByte (Buffer, AccessSize);
  AmlBufferAppend (Buffer, &Address, sizeof (Address));
}

VOID
AmlGenAlias (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Source,
  IN     CONST CHAR8  *Alias
  )
{
  AmlBufferAppendByte (Buffer, AML_ALIAS_OP);
  AmlGenNameString (Buffer, Source);
  AmlGenNameString (Buffer, Alias);
}

STATIC
VOID
AmlGenNamedScope (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST UINT8       *Opcode,
  IN     UINTN             OpcodeSize,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  )
{
  AML_BUFFER Named;
  if (EFI_ERROR (Body->Status)) {
    Buffer->Status = Body->Status;
    return;
  }
  AmlBufferInit (&Named);
  AmlGenNameString (&Named, Path);
  AmlBufferAppend (&Named, Body->Data, Body->Size);
  if (EFI_ERROR (Named.Status)) {
    Buffer->Status = Named.Status;
    AmlBufferFree (&Named);
    return;
  }
  AmlBufferAppend (Buffer, Opcode, OpcodeSize);
  AmlGenWritePkgLength (Buffer, Named.Size);
  AmlBufferAppend (Buffer, Named.Data, Named.Size);
  AmlBufferFree (&Named);
}

VOID
AmlGenDevice (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  )
{
  STATIC CONST UINT8 Opcode[] = { AML_EXT_OP, AML_EXT_DEVICE_OP };
  AmlGenNamedScope (Buffer, Opcode, sizeof (Opcode), Path, Body);
}

VOID
AmlGenThermalZone (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  )
{
  STATIC CONST UINT8 Opcode[] = { AML_EXT_OP, AML_EXT_THERMAL_ZONE_OP };
  AmlGenNamedScope (Buffer, Opcode, sizeof (Opcode), Path, Body);
}

VOID
AmlGenPowerResource (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     UINT8             SystemLevel,
  IN     UINT16            ResourceOrder,
  IN     CONST AML_BUFFER  *Body
  )
{
  STATIC CONST UINT8 Opcode[] = { AML_EXT_OP, AML_EXT_POWER_RES_OP };
  AML_BUFFER Header;
  if (EFI_ERROR (Body->Status)) {
    Buffer->Status = Body->Status;
    return;
  }
  AmlBufferInit (&Header);
  AmlBufferAppendByte (&Header, SystemLevel);
  AmlBufferAppendByte (&Header, (UINT8)(ResourceOrder & 0xFF));
  AmlBufferAppendByte (&Header, (UINT8)(ResourceOrder >> 8));
  AmlBufferAppend (&Header, Body->Data, Body->Size);
  AmlGenNamedScope (Buffer, Opcode, sizeof (Opcode), Path, &Header);
  AmlBufferFree (&Header);
}

VOID
AmlGenScope (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  )
{
  STATIC CONST UINT8 Opcode[] = { AML_SCOPE_OP };
  AmlGenNamedScope (Buffer, Opcode, sizeof (Opcode), Path, Body);
}

VOID
AmlGenRdMemory32Fixed (
  IN OUT AML_BUFFER  *Buffer,
  IN     BOOLEAN     IsReadWrite,
  IN     UINT32      BaseAddress,
  IN     UINT32      Length
  )
{
  AmlBufferAppendByte (Buffer, AML_RD_MEMORY32_FIXED);
  AmlBufferAppendByte (Buffer, 0x09);
  AmlBufferAppendByte (Buffer, 0x00);
  AmlBufferAppendByte (Buffer, IsReadWrite ? BIT0 : 0);
  AmlBufferAppend (Buffer, &BaseAddress, sizeof (BaseAddress));
  AmlBufferAppend (Buffer, &Length, sizeof (Length));
}

VOID
AmlGenRdQWordSpace (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       SpaceType,
  IN     UINT8       GeneralFlags,
  IN     UINT8       TypeFlags,
  IN     UINT64      Minimum,
  IN     UINT64      Maximum,
  IN     UINT64      Translation,
  IN     UINT64      Length
  )
{
  UINT64 Granularity = 0;
  UINT16 Payload = 3 + (5 * sizeof (UINT64));
  AmlBufferAppendByte (Buffer, AML_RD_QWORD_SPACE);
  AmlBufferAppend (Buffer, &Payload, sizeof (Payload));
  AmlBufferAppendByte (Buffer, SpaceType);
  AmlBufferAppendByte (Buffer, GeneralFlags);
  AmlBufferAppendByte (Buffer, TypeFlags);
  AmlBufferAppend (Buffer, &Granularity, sizeof (Granularity));
  AmlBufferAppend (Buffer, &Minimum, sizeof (Minimum));
  AmlBufferAppend (Buffer, &Maximum, sizeof (Maximum));
  AmlBufferAppend (Buffer, &Translation, sizeof (Translation));
  AmlBufferAppend (Buffer, &Length, sizeof (Length));
}

VOID
AmlGenRdWordSpace (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       SpaceType,
  IN     UINT8       GeneralFlags,
  IN     UINT8       TypeFlags,
  IN     UINT16      Minimum,
  IN     UINT16      Maximum,
  IN     UINT16      Translation,
  IN     UINT16      Length
  )
{
  UINT16 Granularity = 0;
  UINT16 Payload = 3 + (5 * sizeof (UINT16));
  AmlBufferAppendByte (Buffer, AML_RD_WORD_SPACE);
  AmlBufferAppend (Buffer, &Payload, sizeof (Payload));
  AmlBufferAppendByte (Buffer, SpaceType);
  AmlBufferAppendByte (Buffer, GeneralFlags);
  AmlBufferAppendByte (Buffer, TypeFlags);
  AmlBufferAppend (Buffer, &Granularity, sizeof (Granularity));
  AmlBufferAppend (Buffer, &Minimum, sizeof (Minimum));
  AmlBufferAppend (Buffer, &Maximum, sizeof (Maximum));
  AmlBufferAppend (Buffer, &Translation, sizeof (Translation));
  AmlBufferAppend (Buffer, &Length, sizeof (Length));
}

//
// GpioIo is how ACPI names a pin: the consumer carries the descriptor and the
// descriptor names its controller by namespace path.  Layout is ACPI 6.5
// 6.4.3.8.1 - a fixed 23-byte header, then the pin table, then the controller
// path as a NUL-terminated string.
//
STATIC
VOID
AmlAppendWord (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT16      Value
  )
{
  AmlBufferAppend (Buffer, &Value, sizeof (Value));
}

VOID
AmlGenRdGpioIo (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     BOOLEAN      ActiveLow,
  IN     CONST CHAR8  *Controller
  )
{
  UINT16 Length, PinOffset, NameOffset, VendorOffset;
  UINTN NameSize = AsciiStrSize (Controller);
  PinOffset    = AML_RD_GPIO_HEADER_SIZE;
  NameOffset   = (UINT16)(PinOffset + sizeof (Pin));
  VendorOffset = (UINT16)(NameOffset + NameSize);
  Length       = (UINT16)(VendorOffset - AML_RD_GPIO_LENGTH_BIAS);
  //
  // A GpioIo descriptor carries no polarity: which level means asserted is
  // the consumer's business, and _DSD's package says it.  These flags are the
  // IO restriction, and leaving it unrestricted lets a driver ask for either
  // direction.
  //
  (VOID)ActiveLow;
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_CONNECTION);
  AmlAppendWord (Buffer, Length);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_REVISION);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_TYPE_IO);
  AmlAppendWord (Buffer, AML_RD_GPIO_CONSUMER);
  AmlAppendWord (Buffer, AML_RD_GPIO_IO_UNRESTRICTED);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_PULL_NONE);
  AmlAppendWord (Buffer, 0);                   // drive strength, unspecified
  AmlAppendWord (Buffer, 0);                   // debounce timeout
  AmlAppendWord (Buffer, PinOffset);
  AmlBufferAppendByte (Buffer, 0);             // resource source index
  AmlAppendWord (Buffer, NameOffset);
  AmlAppendWord (Buffer, VendorOffset);
  AmlAppendWord (Buffer, 0);                   // vendor data length
  AmlAppendWord (Buffer, Pin);
  AmlBufferAppend (Buffer, Controller, NameSize);
}

//
// Exclusive single-pin GpioIo with the given IO restriction.
//
STATIC
VOID
AmlGenRdGpioRestricted (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT16       Restriction,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller,
  IN     CONST UINT8  *VendorData,
  IN     UINT16       VendorLength
  )
{
  UINT16 Length, PinOffset, NameOffset, VendorOffset;
  UINTN NameSize = AsciiStrSize (Controller);
  PinOffset    = AML_RD_GPIO_HEADER_SIZE;
  NameOffset   = (UINT16)(PinOffset + sizeof (Pin));
  VendorOffset = (UINT16)(NameOffset + NameSize);
  Length       = (UINT16)(VendorOffset + VendorLength - AML_RD_GPIO_LENGTH_BIAS);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_CONNECTION);
  AmlAppendWord (Buffer, Length);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_REVISION);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_TYPE_IO);
  AmlAppendWord (Buffer, AML_RD_GPIO_CONSUMER);
  AmlAppendWord (Buffer, Restriction);
  AmlBufferAppendByte (Buffer, (Pull == 0) ? AML_RD_GPIO_PULL_NONE : Pull);
  AmlAppendWord (Buffer, 0);
  AmlAppendWord (Buffer, 0);
  AmlAppendWord (Buffer, PinOffset);
  AmlBufferAppendByte (Buffer, 0);
  AmlAppendWord (Buffer, NameOffset);
  AmlAppendWord (Buffer, VendorOffset);
  AmlAppendWord (Buffer, VendorLength);
  AmlAppendWord (Buffer, Pin);
  AmlBufferAppend (Buffer, Controller, NameSize);
  if (VendorLength != 0) AmlBufferAppend (Buffer, VendorData, VendorLength);
}

VOID
AmlGenRdGpioInput (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller
  )
{
  AmlGenRdGpioRestricted (Buffer, Pin, AML_RD_GPIO_IO_INPUT_ONLY, Pull, Controller, NULL, 0);
}

VOID
AmlGenRdGpioInputVendor (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller,
  IN     CONST UINT8  *VendorData,
  IN     UINT16       VendorLength
  )
{
  AmlGenRdGpioRestricted (Buffer, Pin, AML_RD_GPIO_IO_INPUT_ONLY | AML_RD_GPIO_IO_SHARED, Pull, Controller, VendorData, VendorLength);
}

VOID
AmlGenRdGpioOutput (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     CONST CHAR8  *Controller
  )
{
  AmlGenRdGpioRestricted (Buffer, Pin, AML_RD_GPIO_IO_OUTPUT_ONLY, 0, Controller, NULL, 0);
}

STATIC
VOID
AmlUnpadPath (
  OUT CHAR8        *Path,
  IN  UINTN        Size,
  IN  CONST CHAR8  *Source
  )
{
  UINTN Out = 0, Start, End;
  while ((*Source == '\\') || (*Source == '^')) {
    if (Out + 1 < Size) Path[Out++] = *Source;
    Source++;
  }
  for (;;) {
    for (Start = 0; Source[Start] && (Source[Start] != '.'); Start++) {
    }
    for (End = Start; (End > 1) && (Source[End - 1] == '_'); End--) {
    }
    if ((Out + End + 1) >= Size) break;
    CopyMem (Path + Out, Source, End);
    Out += End;
    if (Source[Start] != '.') break;
    Path[Out++] = '.';
    Source += Start + 1;
  }
  Path[Out] = '\0';
}

VOID
AmlGenRdGpioInt (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT16       IntFlags,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller,
  IN     CONST UINT8  *VendorData,
  IN     UINT16       VendorLength
  )
{
  UINT16 Length, PinOffset, NameOffset, VendorOffset;
  CHAR8 Unpadded[128];
  UINTN NameSize;
  AmlUnpadPath (Unpadded, sizeof (Unpadded), Controller);
  Controller = Unpadded;
  NameSize = AsciiStrSize (Controller);
  PinOffset    = AML_RD_GPIO_HEADER_SIZE;
  NameOffset   = (UINT16)(PinOffset + sizeof (Pin));
  VendorOffset = (UINT16)(NameOffset + NameSize);
  Length       = (UINT16)(VendorOffset + VendorLength - AML_RD_GPIO_LENGTH_BIAS);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_CONNECTION);
  AmlAppendWord (Buffer, Length);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_REVISION);
  AmlBufferAppendByte (Buffer, AML_RD_GPIO_TYPE_INT);
  AmlAppendWord (Buffer, AML_RD_GPIO_CONSUMER);
  AmlAppendWord (Buffer, IntFlags);
  AmlBufferAppendByte (Buffer, Pull);
  AmlAppendWord (Buffer, 0);
  AmlAppendWord (Buffer, 0);
  AmlAppendWord (Buffer, PinOffset);
  AmlBufferAppendByte (Buffer, 0);
  AmlAppendWord (Buffer, NameOffset);
  AmlAppendWord (Buffer, VendorOffset);
  AmlAppendWord (Buffer, VendorLength);
  AmlAppendWord (Buffer, Pin);
  AmlBufferAppend (Buffer, Controller, NameSize);
  if (VendorLength != 0) AmlBufferAppend (Buffer, VendorData, VendorLength);
}

VOID
AmlGenRdI2cSerialBus (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       SlaveAddress,
  IN     UINT32       ConnectionSpeed,
  IN     CONST CHAR8  *Controller
  )
{
  EFI_ACPI_SERIAL_BUS_RESOURCE_I2C_DESCRIPTOR Descriptor;
  UINTN NameSize = AsciiStrSize (Controller);
  ZeroMem (&Descriptor, sizeof (Descriptor));
  Descriptor.Header.Header.Bits.Name = ACPI_LARGE_GENERIC_SERIAL_BUS_CONNECTION_DESCRIPTOR_NAME;
  Descriptor.Header.Header.Bits.Type = 1;
  Descriptor.Header.Length = (UINT16)(sizeof (Descriptor) - sizeof (ACPI_LARGE_RESOURCE_HEADER) + NameSize);
  Descriptor.RevisionId = AML_RD_SERIAL_BUS_REVISION;
  Descriptor.SerialBusType = EFI_ACPI_SERIAL_BUS_RESOURCE_TYPE_I2C;
  Descriptor.GeneralFlags = AML_RD_SERIAL_BUS_CONSUMER;
  Descriptor.TypeSpecificRevisionId = AML_RD_SERIAL_BUS_I2C_REVISION;
  Descriptor.TypeDataLength = (UINT16)(sizeof (Descriptor) - OFFSET_OF (EFI_ACPI_SERIAL_BUS_RESOURCE_I2C_DESCRIPTOR, ConnectionSpeed));
  Descriptor.ConnectionSpeed = ConnectionSpeed;
  Descriptor.SlaveAddress = SlaveAddress;
  AmlBufferAppend (Buffer, &Descriptor, sizeof (Descriptor));
  AmlBufferAppend (Buffer, Controller, NameSize);
}

VOID
AmlGenRdSpiSerialBus (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       DeviceSelection,
  IN     UINT32       ConnectionSpeed,
  IN     UINT8        DataBitLength,
  IN     UINT8        Phase,
  IN     UINT8        Polarity,
  IN     CONST CHAR8  *Controller
  )
{
  EFI_ACPI_SERIAL_BUS_RESOURCE_SPI_DESCRIPTOR Descriptor;
  UINTN NameSize = AsciiStrSize (Controller);
  ZeroMem (&Descriptor, sizeof (Descriptor));
  Descriptor.Header.Header.Bits.Name = ACPI_LARGE_GENERIC_SERIAL_BUS_CONNECTION_DESCRIPTOR_NAME;
  Descriptor.Header.Header.Bits.Type = 1;
  Descriptor.Header.Length = (UINT16)(sizeof (Descriptor) - sizeof (ACPI_LARGE_RESOURCE_HEADER) + NameSize);
  Descriptor.RevisionId = AML_RD_SERIAL_BUS_REVISION;
  Descriptor.SerialBusType = EFI_ACPI_SERIAL_BUS_RESOURCE_TYPE_SPI;
  Descriptor.GeneralFlags = AML_RD_SERIAL_BUS_CONSUMER;
  Descriptor.TypeSpecificRevisionId = AML_RD_SERIAL_BUS_SPI_REVISION;
  Descriptor.TypeDataLength = (UINT16)(sizeof (Descriptor) - OFFSET_OF (EFI_ACPI_SERIAL_BUS_RESOURCE_SPI_DESCRIPTOR, ConnectionSpeed));
  Descriptor.ConnectionSpeed = ConnectionSpeed;
  Descriptor.DataBitLength = DataBitLength;
  Descriptor.Phase = Phase;
  Descriptor.Polarity = Polarity;
  Descriptor.DeviceSelection = DeviceSelection;
  AmlBufferAppend (Buffer, &Descriptor, sizeof (Descriptor));
  AmlBufferAppend (Buffer, Controller, NameSize);
}

VOID
AmlGenRdUartSerialBus (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT32       BaudRate,
  IN     UINT16       Flags,
  IN     UINT8        LinesInUse,
  IN     UINT16       FifoSize,
  IN     CONST CHAR8  *Controller
  )
{
  EFI_ACPI_SERIAL_BUS_RESOURCE_UART_DESCRIPTOR Descriptor;
  UINTN NameSize = AsciiStrSize (Controller);
  ZeroMem (&Descriptor, sizeof (Descriptor));
  Descriptor.Header.Header.Bits.Name = ACPI_LARGE_GENERIC_SERIAL_BUS_CONNECTION_DESCRIPTOR_NAME;
  Descriptor.Header.Header.Bits.Type = 1;
  Descriptor.Header.Length = (UINT16)(sizeof (Descriptor) - sizeof (ACPI_LARGE_RESOURCE_HEADER) + NameSize);
  Descriptor.RevisionId = AML_RD_SERIAL_BUS_REVISION;
  Descriptor.SerialBusType = EFI_ACPI_SERIAL_BUS_RESOURCE_TYPE_UART;
  Descriptor.GeneralFlags = AML_RD_SERIAL_BUS_CONSUMER;
  Descriptor.TypeSpecificFlags = Flags;
  Descriptor.TypeSpecificRevisionId = AML_RD_SERIAL_BUS_UART_REVISION;
  Descriptor.TypeDataLength = (UINT16)(sizeof (Descriptor) - OFFSET_OF (EFI_ACPI_SERIAL_BUS_RESOURCE_UART_DESCRIPTOR, DefaultBaudRate));
  Descriptor.DefaultBaudRate = BaudRate;
  Descriptor.RxFIFO = FifoSize;
  Descriptor.TxFIFO = FifoSize;
  Descriptor.SerialLinesEnabled = LinesInUse;
  AmlBufferAppend (Buffer, &Descriptor, sizeof (Descriptor));
  AmlBufferAppend (Buffer, Controller, NameSize);
}

VOID
AmlGenSizedBuffer (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINTN       Size
  )
{
  AML_BUFFER Body;
  AmlBufferInit (&Body);
  AmlGenInteger (&Body, Size);
  if (EFI_ERROR (Body.Status)) {
    Buffer->Status = Body.Status;
    AmlBufferFree (&Body);
    return;
  }
  AmlBufferAppendByte (Buffer, AML_BUFFER_OP);
  AmlGenWritePkgLength (Buffer, Body.Size);
  AmlBufferAppend (Buffer, Body.Data, Body.Size);
  AmlBufferFree (&Body);
}

VOID
AmlGenRdInterrupt (
  IN OUT AML_BUFFER    *Buffer,
  IN     UINT8         Flags,
  IN     CONST UINT32  *Interrupts,
  IN     UINTN         Count
  )
{
  UINT16 Payload;
  if ((Count == 0) || (Count > MAX_UINT8)) {
    Buffer->Status = EFI_INVALID_PARAMETER;
    return;
  }
  Payload = (UINT16)(2 + (Count * sizeof (UINT32)));
  AmlBufferAppendByte (Buffer, AML_RD_INTERRUPT);
  AmlBufferAppend (Buffer, &Payload, sizeof (Payload));
  AmlBufferAppendByte (Buffer, Flags);
  AmlBufferAppendByte (Buffer, (UINT8)Count);
  AmlBufferAppend (Buffer, Interrupts, Count * sizeof (UINT32));
}
