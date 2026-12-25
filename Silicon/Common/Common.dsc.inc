## @file
#  Device tree infrastructure and DT-driven standard Arm IP (GICv3, generic
#  timer). Vendor neutral.
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[LibraryClasses.common]
  FdtHelperLib|Silicon/Common/Library/FdtHelperLib/FdtHelperLib.inf
  FdtDeviceLib|Silicon/Common/Library/FdtDeviceLib/FdtDeviceLib.inf
  FdtOverlayLib|Silicon/Common/Library/FdtOverlayLib/FdtOverlayLib.inf

[PcdsDynamicDefault.common]
  # Filled in from the device tree by FdtArmGicLib / FdtArmTimerLib.
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x0
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x0
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|0x0
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|0x0
  gArmTokenSpaceGuid.PcdArmArchTimerVirtIntrNum|0x0
  gArmTokenSpaceGuid.PcdArmArchTimerHypIntrNum|0x0
  gArmTokenSpaceGuid.PcdArmArchTimerHypVirtIntrNum|0x0

[Components.common]
  EmbeddedPkg/Drivers/FdtClientDxe/FdtClientDxe.inf
  Silicon/Common/Drivers/FdtOverlayDxe/FdtOverlayDxe.inf
  Silicon/Common/Drivers/FixedRegulatorDxe/FixedRegulatorDxe.inf
  ArmPkg/Drivers/ArmGicDxe/ArmGicV3Dxe.inf {
    <LibraryClasses>
      NULL|Silicon/Common/Library/FdtArmGicLib/FdtArmGicLib.inf
  }
  ArmPkg/Drivers/TimerDxe/TimerDxe.inf {
    <LibraryClasses>
      NULL|Silicon/Common/Library/FdtArmTimerLib/FdtArmTimerLib.inf
  }
