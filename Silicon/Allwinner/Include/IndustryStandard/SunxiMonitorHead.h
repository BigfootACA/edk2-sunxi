/** @file
  Allwinner monitor (BL31) image head. BOOT0 patches the load addresses of
  the other images into it before jumping to the monitor; a FEL loader must
  do the same.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_MONITOR_HEAD_H_
#define SUNXI_MONITOR_HEAD_H_

#include <Base.h>

#pragma pack(1)
typedef struct {
  UINT32    JumpInstruction;
  UINT8     Magic[8];           // "monitor"
  UINT32    ScpBase;
  UINT32    NbootBase;          // BL33 entry
  UINT32    NosBase;
  UINT32    SecureOsBase;
  UINT8     Version[8];
  UINT8     Platform[8];
  UINT32    Reserved;
} SUNXI_MONITOR_HEAD;
#pragma pack()

STATIC_ASSERT (sizeof (SUNXI_MONITOR_HEAD) == 0x30, "monitor head size");

#endif // SUNXI_MONITOR_HEAD_H_
