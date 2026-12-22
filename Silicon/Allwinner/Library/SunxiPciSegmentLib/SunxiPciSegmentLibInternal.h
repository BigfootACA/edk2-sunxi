/** @file
  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_PCI_SEGMENT_LIB_INTERNAL_H_
#define SUNXI_PCI_SEGMENT_LIB_INTERNAL_H_

/**
  Config read of Size (1, 2, 4) bytes at a PCI_SEGMENT_LIB_ADDRESS; all ones
  where no function can respond.
**/
UINT32
SunxiPcieCfgRead (
  IN UINT64  Address,
  IN UINTN   Size
  );

/**
  Config write; dropped where no function can respond. Returns Value.
**/
UINT32
SunxiPcieCfgWrite (
  IN UINT64  Address,
  IN UINTN   Size,
  IN UINT32  Value
  );

#endif
