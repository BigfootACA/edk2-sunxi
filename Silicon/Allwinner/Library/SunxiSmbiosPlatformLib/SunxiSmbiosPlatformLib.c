/** @file
  SmbiosPlatformLib for Allwinner SoCs.

  The chip ID fused into the SID (the "chipid" child of the
  "allwinner,sunxi-sid" node: offset and size in the eFuse) is unique per
  chip. It gives the system serial number (its words in hex) and the
  system UUID: the same 128 bits as an RFC 9562 version 8 (vendor
  specific) UUID, so the UUID is stable for the board and unique to it.

  DRAM type and speed stay unknown: BOOT0 leaves them in its header only
  when it trained DRAM itself, and its parameter layout is not described.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/SmbiosPlatformLib.h>

STATIC CONST CHAR8 *CONST  mSidCompatible[] = { "allwinner,sunxi-sid", NULL };

/**
  Read the 16-byte chip ID.
**/
STATIC
EFI_STATUS
ReadChipId (
  IN  CONST VOID  *Fdt,
  OUT UINT32      ChipId[4]
  )
{
  EFI_PHYSICAL_ADDRESS  Base;
  UINT64                RegSize;
  UINT32                Offset;
  UINT32                Size;
  INT32                 Sid;
  INT32                 Child;
  UINTN                 Index;
  UINT32                Any;
  EFI_STATUS            Status;

  Sid = FdtHelperFindCompatible (Fdt, -1, mSidCompatible, NULL);
  if (Sid < 0) {
    return EFI_NOT_FOUND;
  }

  Status = FdtHelperGetReg (Fdt, Sid, 0, &Base, &RegSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Child = FdtSubnodeOffset (Fdt, Sid, "chipid");
  if ((Child < 0) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, Child, "offset", &Offset)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, Child, "size", &Size)) ||
      (Size < 16) || (Offset + 16 > RegSize))
  {
    return EFI_NOT_FOUND;
  }

  Any = 0;
  for (Index = 0; Index < 4; Index++) {
    ChipId[Index] = MmioRead32 ((UINTN)Base + Offset + Index * 4);
    Any          |= ChipId[Index];
  }

  //
  // Unfused parts read as zero: no identity rather than a shared one.
  //
  return (Any != 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

VOID
EFIAPI
SmbiosPlatformGetInfo (
  IN  CONST VOID            *Fdt,
  OUT SMBIOS_PLATFORM_INFO  *Info
  )
{
  UINT32      ChipId[4];
  GUID        Uuid;
  EFI_STATUS  Status;

  if (Fdt == NULL) {
    return;
  }

  Status = ReadChipId (Fdt, ChipId);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "SmbiosPlatform: no chip ID: %r\n", Status));
    return;
  }

  AsciiSPrint (
    Info->SerialNumber,
    sizeof (Info->SerialNumber),
    "%08x%08x%08x%08x",
    ChipId[0],
    ChipId[1],
    ChipId[2],
    ChipId[3]
    );

  //
  // EFI_GUID field order is the SMBIOS 2.6+ UUID byte order.
  //
  Uuid.Data1 = ChipId[0];
  Uuid.Data2 = (UINT16)ChipId[1];
  Uuid.Data3 = (UINT16)(((ChipId[1] >> 16) & 0x0FFF) | 0x8000);    // version 8
  CopyMem (Uuid.Data4, &ChipId[2], 8);
  Uuid.Data4[0] = (UINT8)((Uuid.Data4[0] & 0x3F) | 0x80);          // RFC 9562 variant
  CopyMem (Info->Uuid, &Uuid, sizeof (Info->Uuid));
  Info->UuidValid = TRUE;
}
