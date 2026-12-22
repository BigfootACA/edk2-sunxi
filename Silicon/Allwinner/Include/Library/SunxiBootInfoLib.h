/** @file
  Accessors for the BL33 image head that BOOT0 filled in. The head is the
  first page of our own FD, so it is reachable from the very first
  instruction without any HOB.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_BOOT_INFO_LIB_H_
#define SUNXI_BOOT_INFO_LIB_H_

#include <Guid/SunxiBootInfoHob.h>
#include <IndustryStandard/SunxiBootHead.h>

/**
  @return The BL33 head at the FD base, or NULL if its magic is wrong.
**/
SUNXI_BOOT_HEAD *
EFIAPI
SunxiGetBootHead (
  VOID
  );

/**
  @return The firmware device tree embedded in the FD (head dtb_offset),
          or NULL if absent or invalid.
**/
VOID *
EFIAPI
SunxiGetFirmwareFdt (
  VOID
  );

/**
  @return DRAM size in bytes reported by BOOT0, or 0 if unknown.
**/
UINT64
EFIAPI
SunxiGetDramSize (
  VOID
  );

/**
  @return Boot medium decoded from storage_type/work_mode.
**/
SUNXI_BOOT_MEDIA
EFIAPI
SunxiGetBootMedia (
  VOID
  );

/**
  @return Human readable name of a boot medium.
**/
CONST CHAR8 *
EFIAPI
SunxiBootMediaName (
  IN SUNXI_BOOT_MEDIA  Media
  );

/**
  @return The SUNXI_BOOT_INFO HOB payload, or NULL before it is built.
**/
SUNXI_BOOT_INFO *
EFIAPI
SunxiGetBootInfoHob (
  VOID
  );

/**
  Determine the DRAM range: base from the firmware device tree /memory node,
  size from BOOT0 (falling back to the device tree, then the PCDs).
**/
VOID
EFIAPI
SunxiGetDramRange (
  OUT UINT64  *DramBase,
  OUT UINT64  *DramSize
  );

#endif // SUNXI_BOOT_INFO_LIB_H_
