## @file
#  Radxa Cubie A7A (Allwinner A733).
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[Defines]
  PLATFORM_NAME                  = RadxaCubieA7A
  PLATFORM_GUID                  = 2ae05f8b-83e4-42da-b9b2-13c0d07ef95a
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x0001001B
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE|NOOPT
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Silicon/Allwinner/Sun60i/A733/A733.fdf

  DEFINE BOARD_DIR               = Platform/Radxa/CubieA7A
  DEFINE SUNXI_BOARD_FV_MODULES  = $(BOARD_DIR)/CubieA7A.Modules.fdf.inc
  DEFINE SUNXI_BOARD_DTB         = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/AARCH64/$(BOARD_DIR)/DeviceTree/CubieA7ADeviceTree/OUTPUT/radxa-cubie-a7a-uefi.dtb
  # Boot package FMP / ESRT FwClass; tools/sunxi_capsule.py reads it here.
  DEFINE SUNXI_FMP_GUID          = f3369d4f-252a-454e-afa8-b82197f08395

!include Silicon/Allwinner/Sun60i/A733/A733.dsc.inc

[Components.common]
  $(BOARD_DIR)/DeviceTree/CubieA7ADeviceTree.inf

  # PMIC: AXP8191 (pmu0) on s_twi0
  Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/AxpRegulatorDxe.inf

  # No USB-C port controller on the board (s_twi1 carries the HYM8563 RTC).
