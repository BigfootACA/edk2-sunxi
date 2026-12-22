## @file
#  Allwinner A733 (sun60iw2p1).
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[Defines]
  DEFINE SUNXI_SOC                 = A733

!include Silicon/Allwinner/Sun60i/Sun60i.dsc.inc

[LibraryClasses.common]
  # SoC data for the AllwinnerPkg providers
  SunxiCcuDataLib|Silicon/Allwinner/Sun60i/A733/Library/A733CcuDataLib/A733CcuDataLib.inf
  SunxiPinctrlDataLib|Silicon/Allwinner/Sun60i/A733/Library/A733PinctrlDataLib/A733PinctrlDataLib.inf

[Components.common]
  # Bring-up tools, built as .efi only (not in the FV): copy to a medium and
  # run from the UEFI Shell.
  Silicon/Allwinner/Sun60i/A733/Application/A733GpuProbeApp/A733GpuProbeApp.inf
