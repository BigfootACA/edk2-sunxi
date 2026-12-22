/** @file
  Allwinner boot package (TOC1 "sunxi-package", boot_package.fex): the
  container BOOT0 loads from the boot medium. Items: "u-boot" (BL33, here
  the edk2 FD), "monitor" (BL31), "scp", optionally "optee".

  All fields are little-endian.

    0x00   header (0x40 bytes)
    0x40   ItemsNr item entries of 0x170 bytes
    ...    item data, each item on a 0x400 boundary
    end    zero padding up to ValidLen (a multiple of 0x4000)

  AddSum is the UINT32 word sum over ValidLen bytes, computed with the
  AddSum field itself replaced by SUNXI_BOOT_HEAD_STAMP.

  Reference: tools/sunxi/toc1.py (the host-side builder and checker);
  placement: tools/sunxi/media.py (single source of truth for the offsets).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_BOOT_PACKAGE_H_
#define SUNXI_BOOT_PACKAGE_H_

#include <Base.h>

#define SUNXI_PACKAGE_NAME            "sunxi-package"
#define SUNXI_PACKAGE_NAME_SIZE       16
#define SUNXI_PACKAGE_MAGIC           0x89119800
#define SUNXI_PACKAGE_HEAD_END        SIGNATURE_32 ('M', 'I', 'E', ';')
#define SUNXI_PACKAGE_ITEM_END        SIGNATURE_32 ('I', 'I', 'E', ';')
#define SUNXI_PACKAGE_ITEM_NAME_SIZE  64
#define SUNXI_PACKAGE_DATA_ALIGN      0x400
#define SUNXI_PACKAGE_ALIGN           0x4000

//
// Where BOOT0 finds the package: byte offset on SD, eMMC and UFS (sector
// 24576 of 512 bytes, the same on all three). SPI NOR (0x40000) is not
// covered here.
//
#define SUNXI_PACKAGE_DISK_OFFSET  (24576 * 512)

#define SUNXI_MONITOR_HEAD_MAGIC  "monitor"

#pragma pack(1)

typedef struct {
  CHAR8     Name[SUNXI_PACKAGE_NAME_SIZE];
  UINT32    Magic;
  UINT32    AddSum;
  UINT32    SerialNum;
  UINT32    Status;
  UINT32    ItemsNr;
  UINT32    ValidLen;
  UINT32    VersionMain;
  UINT32    VersionSub;
  UINT32    Reserved[3];
  UINT32    End;
} SUNXI_PACKAGE_HEADER;

typedef struct {
  CHAR8     Name[SUNXI_PACKAGE_ITEM_NAME_SIZE];
  UINT32    DataOffset;
  UINT32    DataLen;
  UINT32    Encrypt;
  UINT32    Type;
  UINT32    RunAddr;
  UINT32    Index;
  UINT32    Reserved[69];
  UINT32    End;
} SUNXI_PACKAGE_ITEM;

#pragma pack()

STATIC_ASSERT (sizeof (SUNXI_PACKAGE_HEADER) == 0x40, "TOC1 header size");
STATIC_ASSERT (OFFSET_OF (SUNXI_PACKAGE_HEADER, AddSum) == 0x14, "TOC1 add_sum offset");
STATIC_ASSERT (sizeof (SUNXI_PACKAGE_ITEM) == 0x170, "TOC1 item size");

#endif // SUNXI_BOOT_PACKAGE_H_
