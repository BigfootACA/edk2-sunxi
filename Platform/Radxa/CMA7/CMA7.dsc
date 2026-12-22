## @file
#  Radxa CM-A7 (Allwinner A733) compute module, on a CM5-compatible carrier
#  (brought up on a Radxa Taco).
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[Defines]
  PLATFORM_NAME                  = RadxaCMA7
  PLATFORM_GUID                  = 6c7563a0-b93f-4d64-a6c0-8cd694593e50
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x0001001B
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE|NOOPT
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Silicon/Allwinner/Sun60i/A733/A733.fdf

  DEFINE BOARD_DIR               = Platform/Radxa/CMA7
  DEFINE SUNXI_BOARD_FV_MODULES  = $(BOARD_DIR)/CMA7.Modules.fdf.inc
  DEFINE SUNXI_BOARD_DTB         = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/AARCH64/$(BOARD_DIR)/DeviceTree/CMA7DeviceTree/OUTPUT/radxa-cm-a7-uefi.dtb
  # Boot package FMP / ESRT FwClass; tools/sunxi_capsule.py reads it here.
  DEFINE SUNXI_FMP_GUID          = 5501bab8-66a5-4464-829c-21a4d28b6d06

!include Silicon/Allwinner/Sun60i/A733/A733.dsc.inc

[Components.common]
  $(BOARD_DIR)/DeviceTree/CMA7DeviceTree.inf

!if $(CMA7_RTL_DMA_TEST) == TRUE
  MdeModulePkg/Universal/FvSimpleFileSystemDxe/FvSimpleFileSystemDxe.inf
  $(BOARD_DIR)/RtlDmaTest/RtlDmaTest.inf {
!if $(CMA7_RTL_LINK) == TRUE
    <BuildOptions>
      GCC:*_*_AARCH64_CC_FLAGS = -DCMA7_RTL_LINK
!endif
  }
!endif

  # PMIC: AXP8191 (pmu0) on s_twi0 (FES1: "PMU: AXP8191", pmu_chip_id 14)
  Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/AxpRegulatorDxe.inf

  # No USB-C port controller on the module (s_twi1 carries the HYM8563 RTC).
