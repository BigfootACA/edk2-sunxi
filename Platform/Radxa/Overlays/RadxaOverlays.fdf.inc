## @file
#  Compiled Radxa hardware overlay blobs (.dtbo) packed into FvMain as RAW
#  sections under gFdtOverlayFileGuid. FdtOverlayDxe scans these at boot,
#  filters by root compatible, probes hardware live, and applies matches.
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

  FILE FREEFORM = 7b4e9c12-3a6f-4d8e-915c-2f8a4b6d1e30 {   # gFdtOverlayFileGuid
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-radxa-camera-13m-214.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-radxa-camera-8m-219.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-radxa-camera-4k-415.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-radxa-display-8hd.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-radxa-display-10fhd.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-raspi-7inch-touchscreen.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7a-raspi-7inch-touchscreen-2.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-radxa-camera-13m-214-cam2.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-radxa-camera-8m-219-cam2.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-radxa-camera-4k-415-cam2.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-radxa-display-8hd.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-radxa-display-10fhd.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-raspi-7inch-touchscreen.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cubie-a7z-raspi-7inch-touchscreen-2.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cm-a73-rpi-cm5-io-radxa-camera-13m-214.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cm-a73-rpi-cm5-io-radxa-camera-8m-219.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cm-a73-rpi-cm5-io-radxa-camera-4k-415.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cm-a73-rpi-cm5-io-waveshare-camera-4k-415.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cm-a73-rpi-cm5-io-raspberry-pi-7-inch-touchscreen.dtbo
    SECTION RAW = $(WORKSPACE)/$(OUTPUT_DIRECTORY)/$(TARGET)_$(TOOL_CHAIN_TAG)/Overlays/cm-a73-rpi-cm5-io-raspberry-pi-7-inch-touchscreen-2.dtbo
  }
