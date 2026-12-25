## @file
#  Board-specific FvMain modules of the Radxa CM-A7.
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

  INF Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/AxpRegulatorDxe.inf

!include Platform/Radxa/Overlays/RadxaOverlays.fdf.inc

!if $(CMA7_RTL_DMA_TEST) == TRUE
  INF MdeModulePkg/Universal/FvSimpleFileSystemDxe/FvSimpleFileSystemDxe.inf
  INF Platform/Radxa/CMA7/RtlDmaTest/RtlDmaTest.inf
!endif
