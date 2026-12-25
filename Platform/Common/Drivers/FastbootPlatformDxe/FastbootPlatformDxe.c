/** @file
  FASTBOOT_PLATFORM_PROTOCOL for EmbeddedPkg's Android Fastboot app.

  Partitions are the GPT partitions of every block device (SD, eMMC, UFS
  LUNs), named by their GPT partition name. A name present on more than one
  disk is refused unless prefixed with the disk kind: "sd:", "emmc:",
  "ufs:", "usb:" (e.g. "ufs:boot_a").

    flash <name>             write the image at the start of the partition
    erase <name>             zero its first MiB
    getvar product           device tree /model
    getvar partition-size:<name> / partition-type:<name>
    oem partitions           list them on the console

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/AndroidFastbootPlatform.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/PartitionInfo.h>

#define NAME_MAX_LENGTH  36

typedef struct {
  EFI_HANDLE     Handle;
  CHAR8          Name[NAME_MAX_LENGTH + 1];
  CONST CHAR8    *Disk;                 // "sd", "emmc", "ufs", "usb", "disk"
  UINT64         Size;
} FASTBOOT_PARTITION;

STATIC FASTBOOT_PARTITION  *mPartitions;
STATIC UINTN               mPartitionCount;

/**
  Kind of the disk a partition sits on, from the messaging node of its
  device path.
**/
STATIC
CONST CHAR8 *
DiskKind (
  IN EFI_DEVICE_PATH_PROTOCOL  *Path
  )
{
  for ( ; !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
    if (DevicePathType (Path) != MESSAGING_DEVICE_PATH) {
      continue;
    }

    switch (DevicePathSubType (Path)) {
      case MSG_SD_DP:
        return "sd";
      case MSG_EMMC_DP:
        return "emmc";
      case MSG_UFS_DP:
        return "ufs";
      case MSG_USB_DP:
        return "usb";
      default:
        break;
    }
  }

  return "disk";
}

/**
  GPT partition name (UTF-16, not terminated at full length) to ASCII, for
  the Fastboot protocol. Anything else becomes '?'.
**/
STATIC
VOID
CopyPartitionName (
  IN  CONST CHAR16  *Name,
  OUT CHAR8         *Ascii
  )
{
  UINTN  Index;

  for (Index = 0; (Index < NAME_MAX_LENGTH) && (Name[Index] != L'\0'); Index++) {
    Ascii[Index] = ((Name[Index] >= 0x20) && (Name[Index] < 0x7F)) ? (CHAR8)Name[Index] : '?';
  }

  Ascii[Index] = '\0';
}

STATIC
EFI_STATUS
FastbootPlatformInit (
  VOID
  )
{
  EFI_HANDLE                   *Handles;
  UINTN                        Count;
  UINTN                        Index;
  EFI_PARTITION_INFO_PROTOCOL  *Info;
  EFI_BLOCK_IO_PROTOCOL        *BlockIo;
  FASTBOOT_PARTITION           *Part;

  if (mPartitions != NULL) {
    FreePool (mPartitions);
    mPartitions     = NULL;
    mPartitionCount = 0;
  }

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles))) {
    return EFI_SUCCESS;                   // no partitions: getvar still works
  }

  mPartitions = AllocateZeroPool (Count * sizeof (*mPartitions));
  if (mPartitions == NULL) {
    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
        (Info->Type != PARTITION_TYPE_GPT) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)))
    {
      continue;
    }

    Part         = &mPartitions[mPartitionCount];
    Part->Handle = Handles[Index];
    Part->Disk   = DiskKind (DevicePathFromHandle (Handles[Index]));
    Part->Size   = MultU64x32 (BlockIo->Media->LastBlock + 1, BlockIo->Media->BlockSize);
    CopyPartitionName (Info->Info.Gpt.PartitionName, Part->Name);
    if (Part->Name[0] != '\0') {
      mPartitionCount++;
    }
  }

  FreePool (Handles);
  DEBUG ((DEBUG_INFO, "FastbootPlatform: %u named GPT partitions\n", mPartitionCount));
  return EFI_SUCCESS;
}

STATIC
VOID
FastbootPlatformUnInit (
  VOID
  )
{
}

/**
  @retval EFI_NOT_FOUND          No such partition.
  @retval EFI_INVALID_PARAMETER  The name is on several disks: prefix it.
**/
STATIC
EFI_STATUS
FindPartition (
  IN  CONST CHAR8         *Name,
  OUT FASTBOOT_PARTITION  **Found
  )
{
  CONST CHAR8  *Colon;
  UINTN        DiskLength;
  UINTN        Index;
  UINTN        Matches;

  Colon      = AsciiStrStr (Name, ":");
  DiskLength = (Colon != NULL) ? (UINTN)(Colon - Name) : 0;
  Name       = (Colon != NULL) ? Colon + 1 : Name;
  Matches    = 0;
  for (Index = 0; Index < mPartitionCount; Index++) {
    if ((AsciiStrCmp (mPartitions[Index].Name, Name) != 0) ||
        ((DiskLength != 0) && ((AsciiStrLen (mPartitions[Index].Disk) != DiskLength) ||
                               (AsciiStrnCmp (mPartitions[Index].Disk, Name - DiskLength - 1, DiskLength) != 0))))
    {
      continue;
    }

    *Found = &mPartitions[Index];
    Matches++;
  }

  return (Matches == 0) ? EFI_NOT_FOUND : (Matches > 1) ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

STATIC
EFI_STATUS
WritePartition (
  IN FASTBOOT_PARTITION  *Part,
  IN UINTN               Size,
  IN VOID                *Buffer
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_DISK_IO_PROTOCOL   *DiskIo;
  EFI_STATUS             Status;

  if (Size > Part->Size) {
    return EFI_VOLUME_FULL;
  }

  Status = gBS->HandleProtocol (Part->Handle, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (Part->Handle, &gEfiDiskIoProtocolGuid, (VOID **)&DiskIo);
  }

  if (!EFI_ERROR (Status)) {
    Status = DiskIo->WriteDisk (DiskIo, BlockIo->Media->MediaId, 0, Size, Buffer);
  }

  if (!EFI_ERROR (Status)) {
    Status = BlockIo->FlushBlocks (BlockIo);
  }

  DEBUG ((DEBUG_INFO, "FastbootPlatform: %a:%a: %u bytes: %r\n", Part->Disk, Part->Name, Size, Status));
  return Status;
}

STATIC
EFI_STATUS
FastbootPlatformFlash (
  IN CHAR8  *PartitionName,
  IN UINTN  BufferSize,
  IN VOID   *Buffer
  )
{
  FASTBOOT_PARTITION  *Part;
  EFI_STATUS          Status;

  Status = FindPartition (PartitionName, &Part);
  return EFI_ERROR (Status) ? Status : WritePartition (Part, BufferSize, Buffer);
}

STATIC
EFI_STATUS
FastbootPlatformErase (
  IN CHAR8  *PartitionName
  )
{
  FASTBOOT_PARTITION  *Part;
  VOID                *Zero;
  EFI_STATUS          Status;

  Status = FindPartition (PartitionName, &Part);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Zero = AllocateZeroPool (SIZE_1MB);
  if (Zero == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = WritePartition (Part, (UINTN)MIN (Part->Size, SIZE_1MB), Zero);
  FreePool (Zero);
  return Status;
}

STATIC
EFI_STATUS
FastbootPlatformGetVar (
  IN  CHAR8  *Name,
  OUT CHAR8  *Value
  )
{
  CONST VOID          *Fdt;
  CONST CHAR8         *Model;
  FASTBOOT_PARTITION  *Part;

  Value[0] = '\0';
  if (AsciiStrCmp (Name, "product") == 0) {
    Fdt   = FdtHelperGetHobFdt ();
    Model = (Fdt != NULL) ? FdtGetProp (Fdt, 0, "model", NULL) : NULL;
    if (Model != NULL) {
      AsciiStrnCpyS (Value, 61, Model, 60);
    }
  } else if (AsciiStrnCmp (Name, "partition-size:", 15) == 0) {
    if (!EFI_ERROR (FindPartition (Name + 15, &Part))) {
      AsciiSPrint (Value, 61, "0x%lx", Part->Size);
    }
  } else if (AsciiStrnCmp (Name, "partition-type:", 15) == 0) {
    if (!EFI_ERROR (FindPartition (Name + 15, &Part))) {
      AsciiStrCpyS (Value, 61, "raw");
    }
  } else if (AsciiStrCmp (Name, "secure") == 0) {
    AsciiStrCpyS (Value, 61, "no");
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
FastbootPlatformOemCommand (
  IN CHAR8  *Command
  )
{
  UINTN  Index;

  if (AsciiStrCmp (Command, "partitions") == 0) {
    for (Index = 0; Index < mPartitionCount; Index++) {
      Print (L"  %a:%a  %lu MiB\n", mPartitions[Index].Disk, mPartitions[Index].Name,
        RShiftU64 (mPartitions[Index].Size, 20));
    }

    return EFI_SUCCESS;
  }

  return EFI_UNSUPPORTED;
}

STATIC FASTBOOT_PLATFORM_PROTOCOL  mPlatform = {
  FastbootPlatformInit,
  FastbootPlatformUnInit,
  FastbootPlatformFlash,
  FastbootPlatformErase,
  FastbootPlatformGetVar,
  FastbootPlatformOemCommand
};

EFI_STATUS
EFIAPI
FastbootPlatformDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  return gBS->InstallProtocolInterface (&ImageHandle, &gAndroidFastbootPlatformProtocolGuid, EFI_NATIVE_INTERFACE, &mPlatform);
}
