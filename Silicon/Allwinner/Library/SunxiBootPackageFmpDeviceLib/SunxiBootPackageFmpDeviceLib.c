/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file
  FmpDeviceLib for the Allwinner boot package: FmpDxe with this
  library updates the boot_package (BL31, SCP, OP-TEE and this UEFI FD) that
  BOOT0 loads from sector 24576 (12 MiB) of the boot medium. BOOT0 itself
  is not touched.

  The boot medium is the device the device tree raw area node names
  ("edk2-sunxi,optee-rawfs", OpteeSuppDtFindStorage): BOOT0, the package and
  the OP-TEE raw area share it. It must also be the medium BOOT0 loaded this
  firmware from (SD, eMMC or UFS); otherwise nothing is written. The package
  window runs from 12 MiB up to the raw area (0xF80000 on the boards, so at
  most 0x380000 bytes) and must lie outside the GPT and every partition.

  There is one copy and no A/B: FmpDxe authenticates the capsule first
  (FmpAuthenticationLibPkcs7), then this library checks the package format
  (TOC1 header, item table, add_sum; a "u-boot" item that is an edk2-sunxi
  FD with its FV and device tree, a "monitor" item), refuses anything larger
  than the window, writes it and reads it back. A failed write leaves a board
  that only FEL can recover, so nothing is written that has not passed all
  checks.

  Versions: Version is PcdFirmwareRevision of the running firmware, the
  lowest supported version PcdFmpDeviceBuildTimeLowestSupportedVersion; both
  are set from the same build value (build.sh FIRMWARE_REVISION), so a
  capsule older than the running firmware is refused.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/SystemResourceTable.h>
#include <IndustryStandard/SunxiBootHead.h>
#include <IndustryStandard/SunxiBootPackage.h>
#include <Pi/PiFirmwareVolume.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FdtLib.h>
#include <Library/FmpDeviceLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/OpteeSupplicantLib.h>
#include <Library/PcdLib.h>
#include <Library/SunxiBootInfoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <LastAttemptStatus.h>

//
// 12 MiB .. 15.5 MiB: the OP-TEE raw area follows at 0xF80000. The window
// actually used ends at the raw area the device tree names, if that is lower.
//
#define PACKAGE_MAX_SIZE   0x380000
#define PACKAGE_MAX_ITEMS  32
#define IO_CHUNK           SIZE_256KB
#define WRITE_ATTEMPTS     2

//
// ESRT LastAttemptStatus values of this library.
//
#define LAS_NO_BOOT_DISK        (LAST_ATTEMPT_STATUS_DEVICE_LIBRARY_MIN_ERROR_CODE_VALUE + 0)
#define LAS_BAD_PACKAGE         (LAST_ATTEMPT_STATUS_DEVICE_LIBRARY_MIN_ERROR_CODE_VALUE + 1)
#define LAS_NO_PACKAGE_ON_DISK  (LAST_ATTEMPT_STATUS_DEVICE_LIBRARY_MIN_ERROR_CODE_VALUE + 2)
#define LAS_LOCKED              (LAST_ATTEMPT_STATUS_DEVICE_LIBRARY_MIN_ERROR_CODE_VALUE + 3)
#define LAS_NO_MEMORY           (LAST_ATTEMPT_STATUS_DEVICE_LIBRARY_MIN_ERROR_CODE_VALUE + 4)
#define LAS_WRITE_FAILED        (LAST_ATTEMPT_STATUS_DEVICE_LIBRARY_MIN_ERROR_CODE_VALUE + 5)

STATIC CONST CHAR8  mPackageName[SUNXI_PACKAGE_NAME_SIZE]     = SUNXI_PACKAGE_NAME;
STATIC CONST CHAR8  mBootMagic[SUNXI_BOOT_HEAD_MAGIC_SIZE]    = SUNXI_BOOT_HEAD_MAGIC;
STATIC CONST CHAR8  mMonitorMagic[SUNXI_BOOT_HEAD_MAGIC_SIZE] = SUNXI_MONITOR_HEAD_MAGIC;

STATIC BOOLEAN  mLocked;

/**
  Find the boot medium and the end of the package window on it.

  @param[out] BlockIo  The whole device.
  @param[out] Limit    End of the package window, bytes from the device start.
**/
STATIC
EFI_STATUS
FindBootDisk (
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo,
  OUT UINT64                 *Limit
  )
{
  EFI_HANDLE                Handle;
  EFI_DEVICE_PATH_PROTOCOL  *Path, *Last;
  SUNXI_BOOT_MEDIA          Media;
  UINT8                     Want;
  UINT64                    AreaOffset, AreaSize;
  EFI_STATUS                Status;

  Status = OpteeSuppDtFindStorage (&Handle, BlockIo, &AreaOffset, &AreaSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: no boot medium in the device tree raw area node: %r\n", __func__, Status));
    return Status;
  }

  //
  // The medium BOOT0 loaded this firmware from: updating another one would
  // not update what runs, and the version check would be meaningless.
  //
  Media = SunxiGetBootMedia ();
  switch (Media) {
    case SunxiBootMediaSd:
      Want = MSG_SD_DP;
      break;
    case SunxiBootMediaEmmc:
      Want = MSG_EMMC_DP;
      break;
    case SunxiBootMediaUfs:
      Want = MSG_UFS_DP;
      break;
    default:
      DEBUG ((DEBUG_ERROR, "%a: booted from %a, not from a disk\n", __func__, SunxiBootMediaName (Media)));
      return EFI_UNSUPPORTED;
  }

  Last = NULL;
  for (Path = DevicePathFromHandle (Handle); (Path != NULL) && !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
    Last = Path;
  }

  if ((Last == NULL) || (DevicePathType (Last) != MESSAGING_DEVICE_PATH) || (DevicePathSubType (Last) != Want)) {
    DEBUG ((DEBUG_ERROR, "%a: booted from %a, but the raw area node names another device\n", __func__, SunxiBootMediaName (Media)));
    return EFI_UNSUPPORTED;
  }

  if (AreaOffset < SUNXI_PACKAGE_DISK_OFFSET + SUNXI_PACKAGE_ALIGN) {
    DEBUG ((DEBUG_ERROR, "%a: raw area at 0x%lx leaves no room for the package\n", __func__, AreaOffset));
    return EFI_UNSUPPORTED;
  }

  *Limit = MIN (AreaOffset, SUNXI_PACKAGE_DISK_OFFSET + PACKAGE_MAX_SIZE);
  Status = OpteeSuppDtCheckArea (*BlockIo, SUNXI_PACKAGE_DISK_OFFSET, *Limit - SUNXI_PACKAGE_DISK_OFFSET, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: package window 0x%x..0x%lx unusable: %r\n", __func__, SUNXI_PACKAGE_DISK_OFFSET, *Limit, Status));
  }

  return Status;
}

/**
  Read or write Size bytes at Offset through a page-aligned bounce buffer.
**/
STATIC
EFI_STATUS
DiskIo (
  IN     EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN     BOOLEAN                Write,
  IN     UINT64                 Offset,
  IN     UINTN                  Size,
  IN OUT VOID                   *Buffer
  )
{
  UINT32      BlockSize;
  EFI_LBA     Lba;
  EFI_STATUS  Status;

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize == 0) || ((Offset % BlockSize) != 0) || ((Size % BlockSize) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Lba = DivU64x32 (Offset, BlockSize);
  if (Write) {
    Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Lba, Size, Buffer);
  } else {
    Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Lba, Size, Buffer);
  }

  return Status;
}

/**
  Read the package header on the disk.

  @param[out] ValidLen  Package length the header gives (unchecked against the window).

  @retval EFI_NOT_FOUND  The window holds no sunxi-package.
**/
STATIC
EFI_STATUS
ReadDiskHeader (
  IN  EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  OUT UINT32                 *ValidLen
  )
{
  SUNXI_PACKAGE_HEADER  *Header;
  UINTN                 Size;
  EFI_STATUS            Status;

  Size   = MAX (BlockIo->Media->BlockSize, EFI_PAGE_SIZE);
  Header = AllocatePages (EFI_SIZE_TO_PAGES (Size));
  if (Header == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = DiskIo (BlockIo, FALSE, SUNXI_PACKAGE_DISK_OFFSET, BlockIo->Media->BlockSize, Header);
  if (!EFI_ERROR (Status)) {
    if ((CompareMem (Header->Name, mPackageName, sizeof (mPackageName)) != 0) ||
        (Header->Magic != SUNXI_PACKAGE_MAGIC))
    {
      Status = EFI_NOT_FOUND;
    } else {
      *ValidLen = Header->ValidLen;
    }
  }

  FreePages (Header, EFI_SIZE_TO_PAGES (Size));
  return Status;
}

/**
  The "u-boot" item: an edk2-sunxi FD (BL33 head with our run address, the
  FV at its FD offset, the firmware device tree at the head's dtb_offset).
**/
STATIC
BOOLEAN
FdIsValid (
  IN CONST UINT8  *Data,
  IN UINT32       Length
  )
{
  CONST SUNXI_BOOT_HEAD             *Head;
  CONST EFI_FIRMWARE_VOLUME_HEADER  *Fv;
  CONST VOID                        *Fdt;
  UINT64                            FvOffset;
  INT32                             DtbOffset;

  Head = (CONST SUNXI_BOOT_HEAD *)Data;
  if ((Length < sizeof (*Head)) ||
      (CompareMem (Head->BootHead.Magic, mBootMagic, sizeof (mBootMagic)) != 0) ||
      (Head->BootHead.RunAddress != FixedPcdGet64 (PcdFdBaseAddress)))
  {
    DEBUG ((DEBUG_ERROR, "%a: u-boot item has no BL33 head for 0x%lx\n", __func__, FixedPcdGet64 (PcdFdBaseAddress)));
    return FALSE;
  }

  FvOffset = FixedPcdGet64 (PcdFvBaseAddress) - FixedPcdGet64 (PcdFdBaseAddress);
  Fv       = (CONST EFI_FIRMWARE_VOLUME_HEADER *)(Data + FvOffset);
  if ((FvOffset + sizeof (*Fv) > Length) || (Fv->Signature != EFI_FVH_SIGNATURE) ||
      (Fv->FvLength > Length - FvOffset))
  {
    DEBUG ((DEBUG_ERROR, "%a: u-boot item has no firmware volume at 0x%lx\n", __func__, FvOffset));
    return FALSE;
  }

  DtbOffset = Head->BootData.DtbOffset;
  Fdt       = Data + DtbOffset;
  if ((DtbOffset < (INT32)sizeof (*Head)) || ((UINT32)DtbOffset > Length - SIZE_1KB) ||
      (FdtCheckHeader (Fdt) != 0) || (FdtTotalSize (Fdt) > Length - (UINT32)DtbOffset))
  {
    DEBUG ((DEBUG_ERROR, "%a: u-boot item has no device tree at 0x%x\n", __func__, DtbOffset));
    return FALSE;
  }

  return TRUE;
}

/**
  Check a boot package image. MaxSize: room in the package window.
**/
STATIC
BOOLEAN
PackageIsValid (
  IN CONST UINT8  *Image,
  IN UINTN        ImageSize,
  IN UINTN        MaxSize
  )
{
  CONST SUNXI_PACKAGE_HEADER  *Header;
  CONST SUNXI_PACKAGE_ITEM    *Items, *Item, *Fd, *Monitor;
  UINT32                      Index, Other, TableEnd, Sum, Offset;

  Header = (CONST SUNXI_PACKAGE_HEADER *)Image;
  if ((ImageSize < SUNXI_PACKAGE_ALIGN) || (ImageSize > MaxSize)) {
    DEBUG ((DEBUG_ERROR, "%a: size 0x%lx, the window holds 0x%lx\n", __func__, (UINT64)ImageSize, (UINT64)MaxSize));
    return FALSE;
  }

  if ((CompareMem (Header->Name, mPackageName, sizeof (mPackageName)) != 0) ||
      (Header->Magic != SUNXI_PACKAGE_MAGIC) || (Header->End != SUNXI_PACKAGE_HEAD_END))
  {
    DEBUG ((DEBUG_ERROR, "%a: not a sunxi-package\n", __func__));
    return FALSE;
  }

  if ((Header->ValidLen != ImageSize) || ((Header->ValidLen % SUNXI_PACKAGE_ALIGN) != 0) ||
      (Header->ItemsNr == 0) || (Header->ItemsNr > PACKAGE_MAX_ITEMS))
  {
    DEBUG ((DEBUG_ERROR, "%a: valid_len 0x%x (file 0x%lx), %u items\n", __func__, Header->ValidLen, (UINT64)ImageSize, Header->ItemsNr));
    return FALSE;
  }

  TableEnd = sizeof (*Header) + Header->ItemsNr * sizeof (*Items);
  Items    = (CONST SUNXI_PACKAGE_ITEM *)(Image + sizeof (*Header));
  Fd       = NULL;
  Monitor  = NULL;
  for (Index = 0; Index < Header->ItemsNr; Index++) {
    Item = &Items[Index];
    if ((Item->End != SUNXI_PACKAGE_ITEM_END) ||
        (AsciiStrnLenS (Item->Name, sizeof (Item->Name)) == sizeof (Item->Name)) ||
        ((Item->DataOffset % SUNXI_PACKAGE_DATA_ALIGN) != 0) || (Item->DataOffset < TableEnd) ||
        (Item->DataOffset > Header->ValidLen) || (Item->DataLen > Header->ValidLen - Item->DataOffset))
    {
      DEBUG ((DEBUG_ERROR, "%a: item %u: bad entry\n", __func__, Index));
      return FALSE;
    }

    for (Other = 0; Other < Index; Other++) {
      if ((Item->DataOffset < Items[Other].DataOffset + Items[Other].DataLen) &&
          (Items[Other].DataOffset < Item->DataOffset + Item->DataLen))
      {
        DEBUG ((DEBUG_ERROR, "%a: items %u and %u overlap\n", __func__, Other, Index));
        return FALSE;
      }
    }

    if (AsciiStrCmp (Item->Name, "u-boot") == 0) {
      if (Fd != NULL) {
        return FALSE;
      }

      Fd = Item;
    } else if (AsciiStrCmp (Item->Name, "monitor") == 0) {
      if (Monitor != NULL) {
        return FALSE;
      }

      Monitor = Item;
    }
  }

  Sum = 0;
  for (Offset = 0; Offset < Header->ValidLen; Offset += sizeof (UINT32)) {
    Sum += (Offset == OFFSET_OF (SUNXI_PACKAGE_HEADER, AddSum)) ?
           SUNXI_BOOT_HEAD_STAMP : ReadUnaligned32 ((CONST UINT32 *)(Image + Offset));
  }

  if (Sum != Header->AddSum) {
    DEBUG ((DEBUG_ERROR, "%a: add_sum 0x%08x, computed 0x%08x\n", __func__, Header->AddSum, Sum));
    return FALSE;
  }

  if ((Monitor == NULL) || (Monitor->DataLen < 12) ||
      (CompareMem (Image + Monitor->DataOffset + 4, mMonitorMagic, sizeof (mMonitorMagic)) != 0))
  {
    DEBUG ((DEBUG_ERROR, "%a: no monitor (BL31) item\n", __func__));
    return FALSE;
  }

  if (Fd == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no u-boot (UEFI) item\n", __func__));
    return FALSE;
  }

  return FdIsValid (Image + Fd->DataOffset, Fd->DataLen);
}

/**
  A page-aligned copy of the caller's image: the capsule payload has no
  particular alignment, and what is checked is then what gets written.
  Sizes outside what a package window can hold give NULL.
**/
STATIC
UINT8 *
CopyImage (
  IN CONST VOID  *Image,
  IN UINTN       ImageSize
  )
{
  UINT8  *Copy;

  if ((ImageSize < SUNXI_PACKAGE_ALIGN) || (ImageSize > PACKAGE_MAX_SIZE)) {
    DEBUG ((DEBUG_ERROR, "%a: size 0x%lx outside 0x%x..0x%x\n", __func__, (UINT64)ImageSize, SUNXI_PACKAGE_ALIGN, PACKAGE_MAX_SIZE));
    return NULL;
  }

  Copy = AllocatePages (EFI_SIZE_TO_PAGES (ImageSize));
  if (Copy != NULL) {
    CopyMem (Copy, Image, ImageSize);
  }

  return Copy;
}

/**
  Write the package and read it back.

  Image (page aligned, from CopyImage) and ImageSize are checked; the window
  is [SUNXI_PACKAGE_DISK_OFFSET, Limit).
**/
STATIC
EFI_STATUS
WritePackage (
  IN EFI_BLOCK_IO_PROTOCOL                          *BlockIo,
  IN UINT8                                          *Image,
  IN UINTN                                          ImageSize,
  IN UINT64                                         Limit,
  IN EFI_FIRMWARE_MANAGEMENT_UPDATE_IMAGE_PROGRESS  Progress  OPTIONAL
  )
{
  UINT8       *Buffer;
  UINTN       Done, Chunk;
  UINTN       Attempt;
  EFI_STATUS  Status;

  if (SUNXI_PACKAGE_DISK_OFFSET + (UINT64)ImageSize > Limit) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Buffer = AllocatePages (EFI_SIZE_TO_PAGES (IO_CHUNK));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = EFI_DEVICE_ERROR;
  for (Attempt = 0; Attempt < WRITE_ATTEMPTS; Attempt++) {
    for (Done = 0; Done < ImageSize; Done += Chunk) {
      Chunk  = MIN (IO_CHUNK, ImageSize - Done);
      Status = DiskIo (BlockIo, TRUE, SUNXI_PACKAGE_DISK_OFFSET + Done, Chunk, Image + Done);
      if (EFI_ERROR (Status)) {
        break;
      }

      if (Progress != NULL) {
        Progress (5 + (75 * (Done + Chunk)) / ImageSize);
      }
    }

    if (!EFI_ERROR (Status)) {
      Status = BlockIo->FlushBlocks (BlockIo);
    }

    for (Done = 0; !EFI_ERROR (Status) && (Done < ImageSize); Done += Chunk) {
      Chunk  = MIN (IO_CHUNK, ImageSize - Done);
      Status = DiskIo (BlockIo, FALSE, SUNXI_PACKAGE_DISK_OFFSET + Done, Chunk, Buffer);
      if (!EFI_ERROR (Status) && (CompareMem (Buffer, Image + Done, Chunk) != 0)) {
        DEBUG ((DEBUG_ERROR, "%a: read-back mismatch at 0x%lx\n", __func__, (UINT64)(SUNXI_PACKAGE_DISK_OFFSET + Done)));
        Status = EFI_VOLUME_CORRUPTED;
      }

      if (!EFI_ERROR (Status) && (Progress != NULL)) {
        Progress (80 + (20 * (Done + Chunk)) / ImageSize);
      }
    }

    if (!EFI_ERROR (Status)) {
      break;
    }

    DEBUG ((DEBUG_ERROR, "%a: attempt %u: %r\n", __func__, (UINT32)(Attempt + 1), Status));
  }

  FreePages (Buffer, EFI_SIZE_TO_PAGES (IO_CHUNK));
  return Status;
}

EFI_STATUS
EFIAPI
RegisterFmpInstaller (
  IN FMP_DEVICE_LIB_REGISTER_FMP_INSTALLER  Function
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
RegisterFmpUninstaller (
  IN FMP_DEVICE_LIB_REGISTER_FMP_UNINSTALLER  Function
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
FmpDeviceSetContext (
  IN EFI_HANDLE  Handle,
  IN OUT VOID    **Context
  )
{
  return EFI_UNSUPPORTED;
}

/**
  Size of the package on the boot medium (its valid_len), 0 if there is none.
**/
EFI_STATUS
EFIAPI
FmpDeviceGetSize (
  OUT UINTN  *Size
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT64                 Limit;
  UINT32                 ValidLen;
  EFI_STATUS             Status;

  if (Size == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *Size    = 0;
  ValidLen = 0;
  Limit    = 0;
  Status   = FindBootDisk (&BlockIo, &Limit);
  if (!EFI_ERROR (Status)) {
    Status = ReadDiskHeader (BlockIo, &ValidLen);
  }

  if (EFI_ERROR (Status)) {
    return EFI_UNSUPPORTED;
  }

  if (ValidLen > Limit - SUNXI_PACKAGE_DISK_OFFSET) {
    return EFI_DEVICE_ERROR;
  }

  *Size = ValidLen;
  return EFI_SUCCESS;
}

/**
  The ImageTypeId is this FmpDxe instance's FILE_GUID (SUNXI_FMP_GUID per board).
**/
EFI_STATUS
EFIAPI
FmpDeviceGetImageTypeIdGuidPtr (
  OUT EFI_GUID  **Guid
  )
{
  //
  // The ImageTypeId is the FmpDxe module's FILE_GUID (the board's
  // SUNXI_FMP_GUID, set in the DSC <Defines>): this library is linked into
  // FmpDxe, so gEfiCallerIdGuid is that GUID. FmpDxe ASSERTs when neither
  // this nor PcdFmpDeviceImageTypeIdGuid gives a GUID.
  //
  if (Guid == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *Guid = &gEfiCallerIdGuid;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceGetAttributes (
  OUT UINT64  *Supported,
  OUT UINT64  *Setting
  )
{
  if ((Supported == NULL) || (Setting == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Supported = IMAGE_ATTRIBUTE_IMAGE_UPDATABLE | IMAGE_ATTRIBUTE_RESET_REQUIRED |
               IMAGE_ATTRIBUTE_AUTHENTICATION_REQUIRED | IMAGE_ATTRIBUTE_IN_USE;
  *Setting = *Supported;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceGetLowestSupportedVersion (
  OUT UINT32  *LowestSupportedVersion
  )
{
  *LowestSupportedVersion = PcdGet32 (PcdFmpDeviceBuildTimeLowestSupportedVersion);
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceGetVersionString (
  OUT CHAR16  **VersionString
  )
{
  if (VersionString == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *VersionString = AllocateCopyPool (PcdGetSize (PcdFirmwareVersionString), PcdGetPtr (PcdFirmwareVersionString));
  return (*VersionString == NULL) ? EFI_OUT_OF_RESOURCES : EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceGetVersion (
  OUT UINT32  *Version
  )
{
  *Version = PcdGet32 (PcdFirmwareRevision);
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceGetHardwareInstance (
  OUT UINT64  *HardwareInstance
  )
{
  return EFI_UNSUPPORTED;
}

/**
  A copy of the package on the boot medium.
**/
EFI_STATUS
EFIAPI
FmpDeviceGetImage (
  OUT    VOID   *Image,
  IN OUT UINTN  *ImageSize
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT64                 Limit;
  UINT32                 ValidLen;
  VOID                   *Buffer;
  EFI_STATUS             Status;

  if (ImageSize == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ValidLen = 0;
  Limit    = 0;
  Status   = FindBootDisk (&BlockIo, &Limit);
  if (!EFI_ERROR (Status)) {
    Status = ReadDiskHeader (BlockIo, &ValidLen);
  }

  if (EFI_ERROR (Status) || (ValidLen == 0) || (ValidLen > Limit - SUNXI_PACKAGE_DISK_OFFSET) ||
      ((ValidLen % SUNXI_PACKAGE_ALIGN) != 0))
  {
    return EFI_DEVICE_ERROR;
  }

  if (*ImageSize < ValidLen) {
    *ImageSize = ValidLen;
    return EFI_BUFFER_TOO_SMALL;
  }

  if (Image == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Buffer = AllocatePages (EFI_SIZE_TO_PAGES (ValidLen));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = DiskIo (BlockIo, FALSE, SUNXI_PACKAGE_DISK_OFFSET, ValidLen, Buffer);
  if (!EFI_ERROR (Status)) {
    CopyMem (Image, Buffer, ValidLen);
    *ImageSize = ValidLen;
  }

  FreePages (Buffer, EFI_SIZE_TO_PAGES (ValidLen));
  return EFI_ERROR (Status) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceCheckImage (
  IN  CONST VOID  *Image,
  IN  UINTN       ImageSize,
  OUT UINT32      *ImageUpdatable
  )
{
  UINT32  LastAttemptStatus;

  return FmpDeviceCheckImageWithStatus (Image, ImageSize, ImageUpdatable, &LastAttemptStatus);
}

/**
  Format check only (no disk access): the window size is checked again,
  against the actual window, before anything is written.
**/
EFI_STATUS
EFIAPI
FmpDeviceCheckImageWithStatus (
  IN  CONST VOID  *Image,
  IN  UINTN       ImageSize,
  OUT UINT32      *ImageUpdatable,
  OUT UINT32      *LastAttemptStatus
  )
{
  UINT8    *Copy;
  BOOLEAN  Valid;

  if (LastAttemptStatus == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *LastAttemptStatus = LAS_BAD_PACKAGE;
  if ((Image == NULL) || (ImageUpdatable == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *ImageUpdatable = IMAGE_UPDATABLE_INVALID;
  Copy            = CopyImage (Image, ImageSize);
  if (Copy == NULL) {
    return EFI_SUCCESS;
  }

  Valid = PackageIsValid (Copy, ImageSize, PACKAGE_MAX_SIZE);
  FreePages (Copy, EFI_SIZE_TO_PAGES (ImageSize));
  if (Valid) {
    *ImageUpdatable    = IMAGE_UPDATABLE_VALID;
    *LastAttemptStatus = LAST_ATTEMPT_STATUS_SUCCESS;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FmpDeviceSetImage (
  IN  CONST VOID                                     *Image,
  IN  UINTN                                          ImageSize,
  IN  CONST VOID                                     *VendorCode        OPTIONAL,
  IN  EFI_FIRMWARE_MANAGEMENT_UPDATE_IMAGE_PROGRESS  Progress           OPTIONAL,
  IN  UINT32                                         CapsuleFwVersion,
  OUT CHAR16                                         **AbortReason
  )
{
  UINT32  LastAttemptStatus;

  return FmpDeviceSetImageWithStatus (
           Image,
           ImageSize,
           VendorCode,
           Progress,
           CapsuleFwVersion,
           AbortReason,
           &LastAttemptStatus
           );
}

EFI_STATUS
EFIAPI
FmpDeviceSetImageWithStatus (
  IN  CONST VOID                                     *Image,
  IN  UINTN                                          ImageSize,
  IN  CONST VOID                                     *VendorCode        OPTIONAL,
  IN  EFI_FIRMWARE_MANAGEMENT_UPDATE_IMAGE_PROGRESS  Progress           OPTIONAL,
  IN  UINT32                                         CapsuleFwVersion,
  OUT CHAR16                                         **AbortReason,
  OUT UINT32                                         *LastAttemptStatus
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT64                 Limit;
  UINT32                 ValidLen;
  UINT8                  *Copy;
  EFI_STATUS             Status;

  if (LastAttemptStatus == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *LastAttemptStatus = LAST_ATTEMPT_STATUS_ERROR_UNSUCCESSFUL;
  if (Image == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (mLocked) {
    *LastAttemptStatus = LAS_LOCKED;
    return EFI_WRITE_PROTECTED;
  }

  Status = FindBootDisk (&BlockIo, &Limit);
  if (EFI_ERROR (Status)) {
    *LastAttemptStatus = LAS_NO_BOOT_DISK;
    return EFI_ABORTED;
  }

  Copy = CopyImage (Image, ImageSize);
  if (Copy == NULL) {
    *LastAttemptStatus = (ImageSize > PACKAGE_MAX_SIZE) ? LAS_BAD_PACKAGE : LAS_NO_MEMORY;
    return EFI_ABORTED;
  }

  if (!PackageIsValid (Copy, ImageSize, (UINTN)(Limit - SUNXI_PACKAGE_DISK_OFFSET))) {
    *LastAttemptStatus = LAS_BAD_PACKAGE;
    Status             = EFI_ABORTED;
    goto Done;
  }

  //
  // BOOT0 must already find a package here: if not, this is not the place
  // BOOT0 loads from (or the medium was never set up), so write nothing.
  //
  ValidLen = 0;
  Status   = ReadDiskHeader (BlockIo, &ValidLen);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: no boot package on the boot medium at 0x%x: %r\n", __func__, SUNXI_PACKAGE_DISK_OFFSET, Status));
    *LastAttemptStatus = (Status == EFI_OUT_OF_RESOURCES) ? LAS_NO_MEMORY : LAS_NO_PACKAGE_ON_DISK;
    Status             = EFI_ABORTED;
    goto Done;
  }

  DEBUG ((
    DEBUG_INFO,
    "%a: writing 0x%lx bytes (version 0x%08x) at 0x%x, was 0x%x bytes\n",
    __func__,
    (UINT64)ImageSize,
    CapsuleFwVersion,
    SUNXI_PACKAGE_DISK_OFFSET,
    ValidLen
    ));
  if (Progress != NULL) {
    Progress (5);
  }

  Status = WritePackage (BlockIo, Copy, ImageSize, Limit, Progress);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: boot package write failed (%r): the board may need FEL recovery\n", __func__, Status));
    *LastAttemptStatus = (Status == EFI_OUT_OF_RESOURCES) ? LAS_NO_MEMORY : LAS_WRITE_FAILED;
    Status             = EFI_DEVICE_ERROR;
    goto Done;
  }

  if (Progress != NULL) {
    Progress (100);
  }

  *LastAttemptStatus = LAST_ATTEMPT_STATUS_SUCCESS;

Done:
  FreePages (Copy, EFI_SIZE_TO_PAGES (ImageSize));
  return Status;
}

/**
  After the lock event (PcdFmpDeviceLockEventGuid) nothing is written.
**/
EFI_STATUS
EFIAPI
FmpDeviceLock (
  VOID
  )
{
  mLocked = TRUE;
  return EFI_SUCCESS;
}
