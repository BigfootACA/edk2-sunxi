/** @file
  Allwinner "brandy 2.0" BL33 image head (spare_boot_head_t).

  BOOT0 loads the "u-boot" item of the boot package to the head's run
  address, then fills in boot_data (DRAM size, boot medium, ...) before it
  jumps to the monitor (BL31). The vendor BL31 picks the BL33 execution state
  from the first instruction: an AArch64 "b" means 64-bit.

  Reference: Allwinner u-boot include/private_uboot.h, spl-pub
  nboot/main/boot0_main.c (update_uboot_info).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_BOOT_HEAD_H_
#define SUNXI_BOOT_HEAD_H_

#include <Base.h>

#define SUNXI_BOOT_HEAD_MAGIC        "uboot"
#define SUNXI_BOOT_HEAD_MAGIC_SIZE   8
#define SUNXI_BOOT_HEAD_STAMP        0x5F0A6C39
#define SUNXI_BOOT_HEAD_SIZE         0x640

//
// Vendor u-boot conventions relative to the BL33 base. BOOT0 may write a
// boot parameter block just below the 2 MiB mark, so the FD must keep that
// page empty; the DTB conventionally lives at +2 MiB.
//
#define SUNXI_BOOTPARAM_OFFSET       0x1FF000
#define SUNXI_BOOTPARAM_SIZE         0x1000
#define SUNXI_DTB_OFFSET             0x200000

//
// boot_data.storage_type
//
#define SUNXI_STORAGE_NAND      0
#define SUNXI_STORAGE_SD        1
#define SUNXI_STORAGE_EMMC      2
#define SUNXI_STORAGE_NOR       3
#define SUNXI_STORAGE_EMMC3     4
#define SUNXI_STORAGE_SPI_NAND  5
#define SUNXI_STORAGE_SD1       6
#define SUNXI_STORAGE_EMMC0     7
#define SUNXI_STORAGE_UFS       8

//
// boot_data.work_mode
//
#define SUNXI_WORK_MODE_BOOT         0x00
#define SUNXI_WORK_MODE_USB_PRODUCT  0x10

#pragma pack(1)

typedef struct {
  UINT8    Port;
  UINT8    PortNum;
  INT8     MulSel;
  INT8     Pull;
  INT8     DrvLevel;
  INT8     Data;
  UINT8    Reserved[2];
} SUNXI_GPIO_CFG;

typedef struct {
  UINT32    JumpInstruction;
  UINT8     Magic[SUNXI_BOOT_HEAD_MAGIC_SIZE];
  UINT32    CheckSum;
  UINT32    AlignSize;
  UINT32    Length;
  UINT32    UbootLength;
  UINT8     Version[8];
  UINT8     Platform[8];
  UINT32    RunAddress;     // reserved[0] in the vendor header
} SUNXI_BOOT_CTRL_HEAD;

typedef struct {
  UINT32            DramPara[32];
  INT32             RunClock;
  INT32             RunCoreVol;
  INT32             UartPort;
  SUNXI_GPIO_CFG    UartGpio[2];
  INT32             TwiPort;
  SUNXI_GPIO_CFG    TwiGpio[2];
  INT32             WorkMode;
  INT32             StorageType;
  SUNXI_GPIO_CFG    NandGpio[32];
  UINT8             NandSpareData[256];
  SUNXI_GPIO_CFG    SdcardGpio[32];
  UINT8             SdcardSpareData[256];
  UINT8             SecureOsExist;
  UINT8             MonitorExist;
  UINT8             FuncMask;
  UINT8             UbootBackup;
  UINT32            UbootStartSectorInMmc;
  INT32             DtbOffset;
  INT32             BootPackageSize;
  UINT32            DramScanSize;   // MiB
  INT32             Reserved;
  UINT16            PmuType;
  UINT16            UartInput;
  UINT16            KeyInput;
  UINT8             SecureMode;
  UINT8             DebugMode;
  UINT64            ChallengeOffset;
} SUNXI_BOOT_DATA_HEAD;

typedef struct {
  SUNXI_BOOT_CTRL_HEAD    BootHead;
  SUNXI_BOOT_DATA_HEAD    BootData;
  UINT32                  BootExt[15][4];
  UINT8                   Hash[64];
} SUNXI_BOOT_HEAD;

#pragma pack()

STATIC_ASSERT (sizeof (SUNXI_BOOT_CTRL_HEAD) == 0x30, "ctrl head size");
STATIC_ASSERT (OFFSET_OF (SUNXI_BOOT_HEAD, BootData.WorkMode) == 0xE0, "work_mode");
STATIC_ASSERT (OFFSET_OF (SUNXI_BOOT_HEAD, BootData.StorageType) == 0xE4, "storage_type");
STATIC_ASSERT (OFFSET_OF (SUNXI_BOOT_HEAD, BootData.DtbOffset) == 0x4F0, "dtb_offset");
STATIC_ASSERT (OFFSET_OF (SUNXI_BOOT_HEAD, BootData.DramScanSize) == 0x4F8, "dram_scan_size");
STATIC_ASSERT (sizeof (SUNXI_BOOT_HEAD) == SUNXI_BOOT_HEAD_SIZE, "head size");

#endif // SUNXI_BOOT_HEAD_H_
