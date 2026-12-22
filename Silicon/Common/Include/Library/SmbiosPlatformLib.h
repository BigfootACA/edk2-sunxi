/** @file
  Platform data for the device-tree SMBIOS generator (SmbiosDtDxe).

  These are the values the generator cannot find in the device tree or the
  CPU: identifiers fused into the chip and what the boot loader learnt
  about DRAM. A field the platform has no source for stays unknown (empty
  string, zero, FALSE); nothing is made up.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SMBIOS_PLATFORM_LIB_H_
#define SMBIOS_PLATFORM_LIB_H_

#include <Uefi/UefiBaseType.h>

typedef struct {
  CHAR8      SerialNumber[65];        // system serial (types 1, 2, 3); "" = unknown
  BOOLEAN    UuidValid;
  UINT8      Uuid[16];                // type 1 UUID, SMBIOS 2.6+ byte order
  UINT8      MemoryType;              // type 17 memory type (SMBIOS code); 0 = unknown
  UINT16     MemorySpeed;             // type 17 speed in MT/s; 0 = unknown
  CHAR8      MemoryManufacturer[33];  // "" = unknown
} SMBIOS_PLATFORM_INFO;

/**
  Describe the platform.

  @param[in]  Fdt   The running device tree, or NULL.
  @param[out] Info  Zeroed by the caller; the library fills what it knows.
**/
VOID
EFIAPI
SmbiosPlatformGetInfo (
  IN  CONST VOID            *Fdt,
  OUT SMBIOS_PLATFORM_INFO  *Info
  );

#endif // SMBIOS_PLATFORM_LIB_H_
