/** @file
  SmbiosPlatformLib without platform data: everything stays unknown.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/SmbiosPlatformLib.h>

VOID
EFIAPI
SmbiosPlatformGetInfo (
  IN  CONST VOID            *Fdt,
  OUT SMBIOS_PLATFORM_INFO  *Info
  )
{
}
