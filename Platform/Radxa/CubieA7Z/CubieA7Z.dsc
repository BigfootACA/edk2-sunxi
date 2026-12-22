## @file
#  Radxa Cubie A7Z (Allwinner A733).
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[Defines]
  PLATFORM_NAME                  = RadxaCubieA7Z
  PLATFORM_GUID                  = 9f5d55d4-2c23-46ba-8ba2-ded4619bea41
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x0001001B
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE|NOOPT
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Silicon/Allwinner/Sun60i/A733/A733.fdf

  DEFINE BOARD_DIR               = Platform/Radxa/CubieA7Z
  DEFINE SUNXI_BOARD_FV_MODULES  = $(BOARD_DIR)/CubieA7Z.Modules.fdf.inc
  DEFINE SUNXI_BOARD_DTB         = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/AARCH64/$(BOARD_DIR)/DeviceTree/CubieA7ZDeviceTree/OUTPUT/radxa-cubie-a7z-uefi.dtb
  # Boot package FMP / ESRT FwClass; tools/sunxi_capsule.py reads it here.
  DEFINE SUNXI_FMP_GUID          = 9e4dabb4-1d3f-476c-92e3-4b2564d54b34

!include Silicon/Allwinner/Sun60i/A733/A733.dsc.inc

[Components.common]
  $(BOARD_DIR)/DeviceTree/CubieA7ZDeviceTree.inf

  # PMIC: AXP8191 (pmu0) on s_twi0
  Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/AxpRegulatorDxe.inf

  # USB-C port controller: Etek ET7304 (TCPCI) on s_twi1, DWC3 data role
  Silicon/Common/Drivers/TcpciDxe/TcpciDxe.inf
