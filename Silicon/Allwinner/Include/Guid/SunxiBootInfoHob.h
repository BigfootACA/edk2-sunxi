/** @file
  Boot information handed from SEC to DXE: where we booted from, how much
  DRAM BOOT0 detected and what the previous stage passed in x0-x3.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_BOOT_INFO_HOB_H_
#define SUNXI_BOOT_INFO_HOB_H_

#define SUNXI_BOOT_INFO_HOB_GUID \
  { 0x0515e820, 0x7e1a, 0x40ec, { 0xaa, 0x39, 0xfb, 0xf0, 0x49, 0x4c, 0xfa, 0x54 } }

typedef enum {
  SunxiBootMediaUnknown = 0,
  SunxiBootMediaSd,
  SunxiBootMediaEmmc,
  SunxiBootMediaUfs,
  SunxiBootMediaSpiNor,
  SunxiBootMediaSpiNand,
  SunxiBootMediaNand,
  SunxiBootMediaUsbFel,
  SunxiBootMediaMax
} SUNXI_BOOT_MEDIA;

typedef struct {
  SUNXI_BOOT_MEDIA    BootMedia;
  UINT32              StorageType;    // raw boot_data.storage_type
  UINT32              WorkMode;       // raw boot_data.work_mode
  UINT64              DramBase;
  UINT64              DramSize;
  UINT64              EntryArgs[4];   // x0-x3 on entry from BL31
} SUNXI_BOOT_INFO;

extern EFI_GUID  gSunxiBootInfoHobGuid;

#endif // SUNXI_BOOT_INFO_HOB_H_
