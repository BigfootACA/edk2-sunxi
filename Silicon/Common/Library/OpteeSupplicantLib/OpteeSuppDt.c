/** @file
  OpteeSuppStartFromDt: find the fTPM NV raw area from the device tree,
  bring up the block device holding it and start the supplicant.

  Node (firmware only, under /firmware/optee):

    rawfs {
      compatible = "edk2-sunxi,optee-rawfs";
      storage = <&ufs>;           // controller holding the area
      lun = <0>;                  // UFS logical unit (UFS only, default 0)
      offset = <0x0 0x00f80000>;  // bytes from the start of the device
      size = <0x0 0x00080000>;    // bytes
    };

  The controller is matched by the MMIO base in the first node of its
  device path (the vendor hardware node every controller driver here, and
  NonDiscoverableDeviceRegistrationLib, puts first: GUID, then the 64-bit
  base). The handle is connected recursively, so this works before BDS
  connects anything, as long as the storage drivers have been dispatched
  (Tpm2DeviceLibOpteeCrb's depex sees to that for Tcg2Dxe).

  The device must carry a valid GPT, and the area must lie in it outside the
  GPT structures and every partition: an offset written wrong in a tree
  cannot point the supplicant at a file system.

  The node also names the boot medium (BOOT0 and the boot_package are on
  the same device), so OpteeSuppDtFindStorage and OpteeSuppDtCheckArea are
  public: the boot_package FMP device uses them too.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/OpteeSupplicantLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/OpteeRawFsArea.h>

#include "OpteeSupplicantLibInternal.h"

#define GPT_MAX_ENTRIES_BYTES  SIZE_1MB

STATIC CONST CHAR8 *CONST  mRawFsCompatible[] = {
  "edk2-sunxi,optee-rawfs",
  NULL
};

STATIC OPTEE_RAWFS_AREA_PROTOCOL  mArea;

typedef struct {
  UINT64    Base;       // controller MMIO base
  UINT32    Lun;        // UFS only
  UINT64    Offset;
  UINT64    Size;
} RAWFS_DT;

STATIC
EFI_STATUS
ReadU64 (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Value
  )
{
  CONST UINT32  *Cells;
  INT32         Length;

  Cells = FdtGetProp (Fdt, Node, Name, &Length);
  if ((Cells == NULL) || (Length != 2 * sizeof (UINT32))) {
    return EFI_NOT_FOUND;
  }

  *Value = LShiftU64 (Fdt32ToCpu (Cells[0]), 32) | Fdt32ToCpu (Cells[1]);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ReadNode (
  OUT RAWFS_DT  *Dt
  )
{
  CONST VOID    *Fdt;
  CONST UINT32  *Cell;
  INT32         Node, Storage, Length;
  UINT64        Size;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_UNSUPPORTED;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mRawFsCompatible, NULL);
  if ((Node < 0) || !FdtHelperIsAvailable (Fdt, Node)) {
    return EFI_UNSUPPORTED;
  }

  Cell = FdtGetProp (Fdt, Node, "storage", &Length);
  if ((Cell == NULL) || (Length != sizeof (UINT32))) {
    DEBUG ((DEBUG_ERROR, "%a: no storage phandle\n", __func__));
    return EFI_NOT_FOUND;
  }

  Storage = FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (*Cell));
  if ((Storage < 0) || !FdtHelperIsAvailable (Fdt, Storage) ||
      EFI_ERROR (FdtHelperGetReg (Fdt, Storage, 0, &Dt->Base, &Size)))
  {
    DEBUG ((DEBUG_ERROR, "%a: storage controller unusable\n", __func__));
    return EFI_NOT_FOUND;
  }

  Cell    = FdtGetProp (Fdt, Node, "lun", &Length);
  Dt->Lun = ((Cell != NULL) && (Length == sizeof (UINT32))) ? Fdt32ToCpu (*Cell) : 0;

  if (EFI_ERROR (ReadU64 (Fdt, Node, "offset", &Dt->Offset)) ||
      EFI_ERROR (ReadU64 (Fdt, Node, "size", &Dt->Size)))
  {
    DEBUG ((DEBUG_ERROR, "%a: offset / size missing\n", __func__));
    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

/* First device path node is the controller's: vendor HW node, GUID, then a 64-bit base. */
STATIC
BOOLEAN
PathOnController (
  IN CONST EFI_DEVICE_PATH_PROTOCOL  *Path,
  IN UINT64                          Base
  )
{
  if ((Path == NULL) || IsDevicePathEnd (Path) ||
      (DevicePathType (Path) != HARDWARE_DEVICE_PATH) || (DevicePathSubType (Path) != HW_VENDOR_DP) ||
      (DevicePathNodeLength (Path) < sizeof (VENDOR_DEVICE_PATH) + sizeof (UINT64)))
  {
    return FALSE;
  }

  return ReadUnaligned64 ((CONST UINT64 *)((CONST UINT8 *)Path + sizeof (VENDOR_DEVICE_PATH))) == Base;
}

/* The whole device: SD(n), eMMC(n), or UFS(pun, Lun) as the last node. */
STATIC
BOOLEAN
PathIsWholeDevice (
  IN CONST EFI_DEVICE_PATH_PROTOCOL  *Path,
  IN UINT32                          Lun
  )
{
  CONST EFI_DEVICE_PATH_PROTOCOL  *Last;

  for (Last = NULL; !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
    Last = Path;
  }

  if ((Last == NULL) || (DevicePathType (Last) != MESSAGING_DEVICE_PATH)) {
    return FALSE;
  }

  switch (DevicePathSubType (Last)) {
    case MSG_SD_DP:
    case MSG_EMMC_DP:
      return TRUE;
    case MSG_UFS_DP:
      return ((CONST UFS_DEVICE_PATH *)Last)->Lun == Lun;
    default:
      return FALSE;
  }
}

STATIC
VOID
ConnectStorage (
  IN UINT64  Base
  )
{
  EFI_HANDLE                *Handles;
  UINTN                     Count, Index;
  EFI_DEVICE_PATH_PROTOCOL  *Path;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiDevicePathProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiDevicePathProtocolGuid, (VOID **)&Path)) &&
        PathOnController (Path, Base) && (NextDevicePathNode (Path) != NULL) &&
        IsDevicePathEnd (NextDevicePathNode (Path)))
    {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }
  }

  FreePool (Handles);
}

STATIC
EFI_BLOCK_IO_PROTOCOL *
FindBlockIo (
  IN  CONST RAWFS_DT  *Dt,
  OUT EFI_HANDLE      *Handle
  )
{
  EFI_HANDLE                *Handles;
  UINTN                     Count, Index;
  EFI_DEVICE_PATH_PROTOCOL  *Path;
  EFI_BLOCK_IO_PROTOCOL     *BlockIo, *Found;

  Found = NULL;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  for (Index = 0; (Index < Count) && (Found == NULL); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) ||
        BlockIo->Media->LogicalPartition || !BlockIo->Media->MediaPresent)
    {
      continue;
    }

    Path = DevicePathFromHandle (Handles[Index]);
    if (PathOnController (Path, Dt->Base) && PathIsWholeDevice (Path, Dt->Lun)) {
      Found   = BlockIo;
      *Handle = Handles[Index];
    }
  }

  FreePool (Handles);
  return Found;
}

/*
  Primary GPT valid, and [Offset, Offset + Size) inside the usable range,
  past the entry array and clear of every partition. Gives the disk GUID.
*/
EFI_STATUS
EFIAPI
OpteeSuppDtCheckArea (
  IN  EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN  UINT64                 Offset,
  IN  UINT64                 Size,
  OUT EFI_GUID               *DiskGuid  OPTIONAL
  )
{
  EFI_PARTITION_TABLE_HEADER  *Header;
  EFI_PARTITION_ENTRY         *Entry;
  UINT8                       *Block, *Entries;
  UINT32                      BlockSize, Crc, Saved, Index;
  UINT64                      EntriesBytes, First, Last, EntriesEnd;
  EFI_STATUS                  Status;

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize == 0) || ((Offset % BlockSize) != 0) || ((Size % BlockSize) != 0) ||
      (Size == 0) || (Offset + Size < Offset))
  {
    return EFI_INVALID_PARAMETER;
  }

  Entries = NULL;
  Block   = AllocatePool (BlockSize);
  if (Block == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, PRIMARY_PART_HEADER_LBA, BlockSize, Block);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Header = (EFI_PARTITION_TABLE_HEADER *)Block;
  Status = EFI_VOLUME_CORRUPTED;
  if ((Header->Header.Signature != EFI_PTAB_HEADER_ID) || (Header->Header.HeaderSize < sizeof (*Header)) ||
      (Header->Header.HeaderSize > BlockSize) || (Header->SizeOfPartitionEntry < sizeof (EFI_PARTITION_ENTRY)) ||
      ((Header->SizeOfPartitionEntry % 8) != 0))
  {
    DEBUG ((DEBUG_ERROR, "%a: no GPT on the storage device\n", __func__));
    goto Done;
  }

  Saved                  = Header->Header.CRC32;
  Header->Header.CRC32   = 0;
  gBS->CalculateCrc32 (Header, Header->Header.HeaderSize, &Crc);
  Header->Header.CRC32 = Saved;
  if (Crc != Saved) {
    DEBUG ((DEBUG_ERROR, "%a: GPT header CRC mismatch\n", __func__));
    goto Done;
  }

  EntriesBytes = MultU64x32 (Header->NumberOfPartitionEntries, Header->SizeOfPartitionEntry);
  if ((EntriesBytes == 0) || (EntriesBytes > GPT_MAX_ENTRIES_BYTES)) {
    goto Done;
  }

  EntriesBytes = ALIGN_VALUE (EntriesBytes, BlockSize);
  Entries      = AllocatePool ((UINTN)EntriesBytes);
  if (Entries == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Header->PartitionEntryLBA, (UINTN)EntriesBytes, Entries);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = EFI_VOLUME_CORRUPTED;
  gBS->CalculateCrc32 (Entries, Header->NumberOfPartitionEntries * Header->SizeOfPartitionEntry, &Crc);
  if (Crc != Header->PartitionEntryArrayCRC32) {
    DEBUG ((DEBUG_ERROR, "%a: GPT entry array CRC mismatch\n", __func__));
    goto Done;
  }

  // Area in blocks: [First, Last].
  First      = DivU64x32 (Offset, BlockSize);
  Last       = DivU64x32 (Offset + Size, BlockSize) - 1;
  EntriesEnd = Header->PartitionEntryLBA + DivU64x32 (EntriesBytes, BlockSize);
  Status     = EFI_ACCESS_DENIED;
  if ((First < EntriesEnd) || (First <= PRIMARY_PART_HEADER_LBA) || (Last > Header->LastUsableLBA)) {
    DEBUG ((DEBUG_ERROR, "%a: area 0x%lx+0x%lx overlaps the GPT\n", __func__, Offset, Size));
    goto Done;
  }

  for (Index = 0; Index < Header->NumberOfPartitionEntries; Index++) {
    Entry = (EFI_PARTITION_ENTRY *)(Entries + (UINTN)Index * Header->SizeOfPartitionEntry);
    if (IsZeroGuid (&Entry->PartitionTypeGUID)) {
      continue;
    }

    if ((First <= Entry->EndingLBA) && (Entry->StartingLBA <= Last)) {
      DEBUG ((DEBUG_ERROR, "%a: area 0x%lx+0x%lx overlaps partition %u (LBA %lu..%lu)\n", __func__,
        Offset, Size, Index + 1, Entry->StartingLBA, Entry->EndingLBA));
      goto Done;
    }
  }

  if (DiskGuid != NULL) {
    CopyGuid (DiskGuid, &Header->DiskGUID);
  }

  Status = EFI_SUCCESS;

Done:
  if (Entries != NULL) {
    FreePool (Entries);
  }

  FreePool (Block);
  return Status;
}

EFI_STATUS
EFIAPI
OpteeSuppDtFindStorage (
  OUT EFI_HANDLE             *Handle      OPTIONAL,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo,
  OUT UINT64                 *AreaOffset,
  OUT UINT64                 *AreaSize
  )
{
  RAWFS_DT    Dt;
  EFI_HANDLE  Found;
  EFI_STATUS  Status;

  Status = ReadNode (&Dt);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *BlockIo = FindBlockIo (&Dt, &Found);
  if (*BlockIo == NULL) {
    ConnectStorage (Dt.Base);
    *BlockIo = FindBlockIo (&Dt, &Found);
  }

  if (*BlockIo == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no block device on the controller at 0x%lx (LUN %u)\n", __func__, Dt.Base, Dt.Lun));
    return EFI_NOT_FOUND;
  }

  if (Handle != NULL) {
    *Handle = Found;
  }

  *AreaOffset = Dt.Offset;
  *AreaSize   = Dt.Size;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
OpteeSuppStartFromDt (
  VOID
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_GUID               DiskGuid;
  EFI_HANDLE             Handle;
  UINT64                 Offset, Size;
  EFI_STATUS             Status;

  if (OpteeSuppFindRemote ()) {
    return EFI_SUCCESS;     // another module runs it and installed the area protocol
  }

  Status = OpteeSuppDtFindStorage (NULL, &BlockIo, &Offset, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = OpteeSuppDtCheckArea (BlockIo, Offset, Size, &DiskGuid);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = OpteeSuppStart (BlockIo, Offset, Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  mArea.Revision = OPTEE_RAWFS_AREA_REVISION;
  CopyGuid (&mArea.DiskGuid, &DiskGuid);
  mArea.Offset = Offset;
  mArea.Size   = Size;
  OpteeSuppGetShm (&mArea.ShmBase, &mArea.ShmSize);
  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gOpteeRawFsAreaProtocolGuid, &mArea, NULL);
  DEBUG ((DEBUG_INFO, "%a: disk %g area 0x%lx+0x%lx: %r\n", __func__, &DiskGuid, Offset, Size, Status));
  return EFI_SUCCESS;
}
