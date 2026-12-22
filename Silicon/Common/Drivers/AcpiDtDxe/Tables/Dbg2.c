/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "Dbg2.h"

#define DBG2_TABLE_REVISION   1
#define DBG2_DEVICE_REVISION  1

VOID
AcpiDbg2Record (
  IN OUT ACPI_DBG2_PORTS  *Ports,
  IN     CONST DBG2_PORT  *Port
  )
{
  UINTN Slot, Index;
  if (Ports->Count >= DBG2_MAX_PORTS) {
    DEBUG ((
      DEBUG_WARN,
      "%a: more than %u debug ports; 0x%lx is not published\n",
      __func__, (UINT32)DBG2_MAX_PORTS, Port->Base[0]
    ));
    return;
  }
  if ((Port->Type == EFI_ACPI_DBG2_PORT_TYPE_SERIAL) && (Ports->Count != 0)) {
    CopyMem (&Ports->Entries[1], &Ports->Entries[0], Ports->Count * sizeof (*Port));
    CopyMem (&Ports->Names[1], &Ports->Names[0], Ports->Count * sizeof (Ports->Names[0]));
    Slot = 0;
  } else {
    Slot = Ports->Count;
  }
  CopyMem (&Ports->Entries[Slot], Port, sizeof (*Port));
  ZeroMem (Ports->Names[Slot], sizeof (Ports->Names[Slot]));
  if (Port->Name != NULL) {
    AsciiStrnCpyS (Ports->Names[Slot], sizeof (Ports->Names[Slot]), Port->Name, sizeof (Ports->Names[Slot]) - 1);
  }
  Ports->Count++;
  for (Index = 0; Index < Ports->Count; Index++) {
    Ports->Entries[Index].Name = (Ports->Names[Index][0] != '\0') ? Ports->Names[Index] : NULL;
  }
}

STATIC
UINTN
Dbg2CopyName (
  OUT CHAR8        *Dst OPTIONAL,
  IN  CONST CHAR8  *Name
  )
{
  UINTN Out, Length;
  Out = 0;
  while ((*Name == '\\') || (*Name == '^')) {
    if (Dst) Dst[Out] = *Name;
    Out++;
    Name++;
  }
  while (*Name != '\0') {
    for (Length = 0; (Name[Length] != '\0') && (Name[Length] != '.'); Length++);
    while ((Length > 1) && (Name[Length - 1] == '_')) Length--;
    if (Dst) CopyMem (Dst + Out, Name, Length);
    Out += Length;
    while ((*Name != '\0') && (*Name != '.')) Name++;
    if (*Name == '.') {
      if (Dst) Dst[Out] = '.';
      Out++;
      Name++;
    }
  }
  if (Dst) Dst[Out] = '\0';
  return Out + 1;
}

STATIC
UINTN
Dbg2EmitEntry (
  OUT UINT8            *Ptr,
  IN  CONST DBG2_PORT  *Port
  )
{
  EFI_ACPI_DBG2_DEBUG_DEVICE_INFORMATION_STRUCT *Info;
  EFI_ACPI_6_5_GENERIC_ADDRESS_STRUCTURE *Window;
  UINT32 Size;
  UINTN NameSize, OemOffset, Index;
  NameSize = Dbg2CopyName (NULL, Port->Name);
  OemOffset = DBG2_ENTRY_SIZE (Port->WindowCount, NameSize);
  Info = (EFI_ACPI_DBG2_DEBUG_DEVICE_INFORMATION_STRUCT *)Ptr;
  Info->Revision                        = DBG2_DEVICE_REVISION;
  Info->Length                          = (UINT16)(OemOffset + Port->OemDataSize);
  Info->NumberofGenericAddressRegisters = (UINT8)Port->WindowCount;
  Info->NameSpaceStringLength           = (UINT16)NameSize;
  Info->NameSpaceStringOffset           = (UINT16)DBG2_NAME_OFFSET (Port->WindowCount);
  Info->OemDataLength                   = Port->OemDataSize;
  Info->OemDataOffset                   = Port->OemDataSize ? (UINT16)OemOffset : 0;
  Info->PortType                        = Port->Type;
  Info->PortSubtype                     = Port->Subtype;
  Info->BaseAddressRegisterOffset       = (UINT16)DBG2_BASE_OFFSET (Port->WindowCount);
  Info->AddressSizeOffset               = (UINT16)DBG2_SIZE_OFFSET (Port->WindowCount);
  for (Index = 0; Index < Port->WindowCount; Index++) {
    Window = (EFI_ACPI_6_5_GENERIC_ADDRESS_STRUCTURE *)(Ptr + DBG2_BASE_OFFSET (Port->WindowCount) + Index * sizeof (*Window));
    Window->AddressSpaceId    = EFI_ACPI_6_5_SYSTEM_MEMORY;
    Window->RegisterBitWidth  = 32;
    Window->RegisterBitOffset = 0;
    Window->AccessSize        = EFI_ACPI_6_5_DWORD;
    Window->Address           = Port->Base[Index];
    Size = Port->Size[Index];
    CopyMem (Ptr + DBG2_SIZE_OFFSET (Port->WindowCount) + Index * sizeof (Size), &Size, sizeof (Size));
  }
  Dbg2CopyName ((CHAR8 *)(Ptr + DBG2_NAME_OFFSET (Port->WindowCount)), Port->Name);
  if (Port->OemDataSize)
    CopyMem (Ptr + OemOffset, Port->OemData, Port->OemDataSize);
  return OemOffset + Port->OemDataSize;
}

EFI_STATUS
EFIAPI
GenerateDbg2 (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_DEBUG_PORT_2_DESCRIPTION_TABLE *Dbg2;
  CONST DBG2_PORT *Ports;
  UINT8 *Ptr;
  UINTN Count, Length, Index;
  if (!Context->Dbg2) return EFI_UNSUPPORTED;
  Ports = Context->Dbg2->Entries;
  Count = Context->Dbg2->Count;
  if (Count == 0) {
    DEBUG ((DEBUG_INFO, "%a: no debug port to publish\n", __func__));
    return EFI_UNSUPPORTED;
  }
  Length = sizeof (*Dbg2);
  for (Index = 0; Index < Count; Index++) {
    UINTN EntrySize;
    if ((Ports[Index].WindowCount == 0) ||
        (Ports[Index].WindowCount > DBG2_MAX_WINDOWS) || !Ports[Index].Name ||
        (Ports[Index].OemDataSize && !Ports[Index].OemData))
      return EFI_INVALID_PARAMETER;
    EntrySize = DBG2_ENTRY_SIZE (Ports[Index].WindowCount, Dbg2CopyName (NULL, Ports[Index].Name)) +
                Ports[Index].OemDataSize;
    if (EntrySize > MAX_UINT16) return EFI_BAD_BUFFER_SIZE;
    Length += EntrySize;
  }
  if (!(Dbg2 = AllocateZeroPool (Length))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    &Dbg2->Header,
    EFI_ACPI_6_5_DEBUG_PORT_2_TABLE_SIGNATURE,
    (UINT32)Length,
    DBG2_TABLE_REVISION,
    ACPI_CREATOR_ID_INTL
  );
  Dbg2->OffsetDbgDeviceInfo = sizeof (*Dbg2);
  Dbg2->NumberDbgDeviceInfo = (UINT32)Count;
  Ptr = (UINT8 *)(Dbg2 + 1);
  for (Index = 0; Index < Count; Index++) {
    Ptr += Dbg2EmitEntry (Ptr, &Ports[Index]);
    DEBUG ((
      DEBUG_INFO,
      "%a: %a port at 0x%lx, %u windows, subtype 0x%x, %a\n",
      __func__,
      (Ports[Index].Type == EFI_ACPI_DBG2_PORT_TYPE_SERIAL) ? "serial" : "USB",
      Ports[Index].Base[0], (UINT32)Ports[Index].WindowCount, Ports[Index].Subtype, Ports[Index].Name
    ));
  }
  ASSERT ((UINTN)(Ptr - (UINT8 *)Dbg2) == Length);
  *Table = &Dbg2->Header;
  return EFI_SUCCESS;
}
