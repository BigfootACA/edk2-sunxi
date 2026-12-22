/** @file
  Write BOOT0's DRAM parameters back to the BOOT0 on the boot medium, as
  vendor u-boot does, so the next boot skips the DRAM auto scan.

  BOOT0 copies the DRAM parameters it ended up with (after the rank, width
  and size scan) into the BL33 head. When they differ from the copy in the
  BOOT0 header on the boot medium, that copy is replaced and the eGON
  checksum recomputed. Nothing board-specific is built in: the values are
  BOOT0's own, and they are a fixed point, so this writes once.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/SunxiBootInfoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

#define BOOT0_MAGIC            "eGON.BT0"
#define BOOT0_MAGIC_OFFSET     0x04
#define BOOT0_CHECKSUM_OFFSET  0x0C
#define BOOT0_LENGTH_OFFSET    0x10
#define BOOT0_DRAM_PARA        0x38
#define BOOT0_DRAM_PARA_SIZE   (32 * sizeof (UINT32))
#define BOOT0_DRAM_EXT         0x348     // "DRAM.ext" board-ID parameter table
#define BOOT0_DRAM_EXT_END     0xAF4
#define BOOT0_MAX_LENGTH       SIZE_1MB
#define BOOT0_SECTOR_SD        256       // 512-byte sectors, SD and eMMC
#define BOOT0_SECTOR_UFS       2064      // UFS LU0

STATIC
UINT32
Boot0Checksum (
  IN CONST UINT8  *Image,
  IN UINT32       Length
  )
{
  UINT32  Sum;
  UINT32  Offset;

  Sum = 0;
  for (Offset = 0; Offset < Length; Offset += sizeof (UINT32)) {
    Sum += (Offset == BOOT0_CHECKSUM_OFFSET) ? SUNXI_BOOT_HEAD_STAMP : ReadUnaligned32 ((CONST UINT32 *)(Image + Offset));
  }

  return Sum;
}

/**
  Whether the handle is the boot medium's whole device (SD / eMMC / UFS LU0).
**/
STATIC
BOOLEAN
IsBootDevice (
  IN EFI_HANDLE        Handle,
  IN SUNXI_BOOT_MEDIA  Media
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Path;
  EFI_DEVICE_PATH_PROTOCOL  *Last;

  Path = DevicePathFromHandle (Handle);
  if (Path == NULL) {
    return FALSE;
  }

  for (Last = NULL; !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
    Last = Path;
  }

  if ((Last == NULL) || (DevicePathType (Last) != MESSAGING_DEVICE_PATH)) {
    return FALSE;
  }

  switch (Media) {
    case SunxiBootMediaSd:
      return DevicePathSubType (Last) == MSG_SD_DP;
    case SunxiBootMediaEmmc:
      return DevicePathSubType (Last) == MSG_EMMC_DP;
    case SunxiBootMediaUfs:
      return (DevicePathSubType (Last) == MSG_UFS_DP) && (((UFS_DEVICE_PATH *)Last)->Lun == 0);
    default:
      return FALSE;
  }
}

/**
  Check the BOOT0 at Offset of BlockIo and replace its DRAM parameters.
**/
STATIC
EFI_STATUS
UpdateBoot0 (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN UINT64                 Offset,
  IN CONST UINT32           *DramPara
  )
{
  UINT32      BlockSize;
  EFI_LBA     Lba;
  UINT32      Length;
  UINTN       Bytes;
  UINTN       HeadBytes;
  UINT8       *Image;
  UINTN       Index;
  EFI_STATUS  Status;

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize == 0) || (BlockSize > SIZE_4KB) || ((Offset % BlockSize) != 0) || BlockIo->Media->ReadOnly) {
    return EFI_UNSUPPORTED;
  }

  Lba   = DivU64x32 (Offset, BlockSize);
  Image = AllocatePages (EFI_SIZE_TO_PAGES (BOOT0_MAX_LENGTH));
  if (Image == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Lba, SIZE_4KB, Image);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Length = ReadUnaligned32 ((UINT32 *)(Image + BOOT0_LENGTH_OFFSET));
  if ((CompareMem (Image + BOOT0_MAGIC_OFFSET, BOOT0_MAGIC, 8) != 0) ||
      (Length < SIZE_4KB) || (Length > BOOT0_MAX_LENGTH) || ((Length % BlockSize) != 0))
  {
    Status = EFI_NOT_FOUND;
    goto Done;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Lba, Length, Image);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  if (Boot0Checksum (Image, Length) != ReadUnaligned32 ((UINT32 *)(Image + BOOT0_CHECKSUM_OFFSET))) {
    DEBUG ((DEBUG_WARN, "%a: BOOT0 checksum mismatch, left alone\n", __func__));
    Status = EFI_CRC_ERROR;
    goto Done;
  }

  //
  // Same DRAM clock and type, and no board-ID table that could select
  // another parameter set: otherwise these are not the parameters it uses.
  //
  if ((ReadUnaligned32 ((UINT32 *)(Image + BOOT0_DRAM_PARA)) != DramPara[0]) ||
      (ReadUnaligned32 ((UINT32 *)(Image + BOOT0_DRAM_PARA + 4)) != DramPara[1]))
  {
    DEBUG ((DEBUG_WARN, "%a: BOOT0 DRAM clock / type differ from this boot's, left alone\n", __func__));
    Status = EFI_UNSUPPORTED;
    goto Done;
  }

  if (CompareMem (Image + BOOT0_DRAM_EXT, "DRAM.ext", 8) == 0) {
    for (Index = BOOT0_DRAM_EXT + 8; Index < BOOT0_DRAM_EXT_END; Index++) {
      if (Image[Index] != 0) {
        DEBUG ((DEBUG_WARN, "%a: BOOT0 has board-ID DRAM parameters, left alone\n", __func__));
        Status = EFI_UNSUPPORTED;
        goto Done;
      }
    }
  }

  if (CompareMem (Image + BOOT0_DRAM_PARA, DramPara, BOOT0_DRAM_PARA_SIZE) == 0) {
    DEBUG ((DEBUG_INFO, "%a: BOOT0 DRAM parameters up to date\n", __func__));
    Status = EFI_SUCCESS;
    goto Done;
  }

  CopyMem (Image + BOOT0_DRAM_PARA, DramPara, BOOT0_DRAM_PARA_SIZE);
  WriteUnaligned32 ((UINT32 *)(Image + BOOT0_CHECKSUM_OFFSET), Boot0Checksum (Image, Length));

  HeadBytes = ALIGN_VALUE (BOOT0_DRAM_PARA + BOOT0_DRAM_PARA_SIZE, BlockSize);
  Bytes     = HeadBytes;
  Status    = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Lba, Bytes, Image);
  if (!EFI_ERROR (Status)) {
    Status = BlockIo->FlushBlocks (BlockIo);
  }

  DEBUG ((
    DEBUG_WARN,
    "%a: BOOT0 DRAM parameters written back (para1 0x%x para2 0x%x tpr13 0x%x): %r\n",
    __func__,
    DramPara[6],
    DramPara[7],
    DramPara[30],
    Status
    ));

Done:
  FreePages (Image, EFI_SIZE_TO_PAGES (BOOT0_MAX_LENGTH));
  return Status;
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SUNXI_BOOT_HEAD        *Head;
  SUNXI_BOOT_MEDIA       Media;
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT64                 Offset;
  EFI_STATUS             Status;

  gBS->CloseEvent (Event);

  Head  = SunxiGetBootHead ();
  Media = SunxiGetBootMedia ();
  if ((Head == NULL) || (Head->BootData.DramPara[0] == 0)) {
    return;
  }

  switch (Media) {
    case SunxiBootMediaSd:
    case SunxiBootMediaEmmc:
      Offset = BOOT0_SECTOR_SD * 512ULL;
      break;
    case SunxiBootMediaUfs:
      Offset = BOOT0_SECTOR_UFS * 512ULL;
      break;
    default:
      return;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) ||
        BlockIo->Media->LogicalPartition || !BlockIo->Media->MediaPresent ||
        !IsBootDevice (Handles[Index], Media))
    {
      continue;
    }

    UpdateBoot0 (BlockIo, Offset, Head->BootData.DramPara);
    break;
  }

  FreePool (Handles);
}

EFI_STATUS
EFIAPI
SunxiDramParaDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Event;

  return EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL, &Event);
}
