/** @file
  Where the fTPM NV raw area is, for the OS supplicants.

  OpteeSupplicantLib installs this once the UEFI supplicant has mounted the
  area and opened the fTPM TA session. AcpiDtDxe turns it into the OS
  supplicant device (\_SB.TEE0, _DSD: shm-base / shm-size / rawfs-disk-guid
  / rawfs-offset / rawfs-size); without it no such device is published.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef OPTEE_RAWFS_AREA_PROTOCOL_H_
#define OPTEE_RAWFS_AREA_PROTOCOL_H_

#define OPTEE_RAWFS_AREA_PROTOCOL_GUID \
  { 0xf9b64fb7, 0xaa2e, 0x4c22, { 0xbf, 0x20, 0xdd, 0xc3, 0x6a, 0xf8, 0xc4, 0x0e } }

#define OPTEE_RAWFS_AREA_REVISION  1

typedef struct {
  UINT32      Revision;
  EFI_GUID    DiskGuid;     // GPT DiskGUID of the whole device holding the area
  UINT64      Offset;       // bytes from the start of that device, 4 KiB aligned
  UINT64      Size;         // bytes, 4 KiB aligned
  UINT64      ShmBase;      // OP-TEE static SHM the supplicants use (fTPM CRB window excluded)
  UINT64      ShmSize;
} OPTEE_RAWFS_AREA_PROTOCOL;

extern EFI_GUID  gOpteeRawFsAreaProtocolGuid;

#endif
