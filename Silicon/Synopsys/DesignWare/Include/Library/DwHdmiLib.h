/** @file
  Synopsys DesignWare HDMI TX controller (byte registers), generic part:
  video timing / packetizer / sampler / infoframe, main controller clocks,
  the PHY I2C master with the gen2 PHY power-up sequence, the DDC I2C
  master (EDID) and hot plug. SoC glue supplies the register base, the PHY
  register values and anything outside the core (PLLs, clocks, pads).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef DW_HDMI_LIB_H_
#define DW_HDMI_LIB_H_

#include <Uefi/UefiBaseType.h>

typedef struct {
  UINT32     PixelClockKhz;
  UINT16     HActive;
  UINT16     HFrontPorch;
  UINT16     HSync;
  UINT16     HBackPorch;
  UINT16     VActive;
  UINT16     VFrontPorch;
  UINT16     VSync;
  UINT16     VBackPorch;
  BOOLEAN    HSyncPositive;
  BOOLEAN    VSyncPositive;
  UINT8      Vic;            // CEA-861 video identification code, 0: none
} DW_HDMI_MODE;

//
// One PHY-internal register write (through PHY_I2CM).
//
typedef struct {
  UINT8     Reg;
  UINT16    Value;
} DW_HDMI_PHY_REG;

/**
  One-time controller init: DDC I2C master (standard mode for a SfrKhz
  isfr clock), PHY sense enable, interrupts muted.
**/
VOID
EFIAPI
DwHdmiInit (
  IN UINTN   Base,
  IN UINT32  SfrKhz
  );

/**
  @return TRUE when the sink asserts hot plug.
**/
BOOLEAN
EFIAPI
DwHdmiHotPlug (
  IN UINTN  Base
  );

/**
  Read one 128-byte EDID block over DDC (segment pointer for blocks >= 2).
**/
EFI_STATUS
EFIAPI
DwHdmiReadEdid (
  IN  UINTN  Base,
  IN  UINTN  Block,
  OUT UINT8  *Buffer
  );

/**
  Program the frame composer, packetizer, sampler (RGB 8 bit, no CSC) and,
  for an HDMI sink, the AVI infoframe (full range RGB); AV mute stays on.
  Puts the PHY in standby first.
**/
VOID
EFIAPI
DwHdmiSetMode (
  IN UINTN               Base,
  IN CONST DW_HDMI_MODE  *Mode,
  IN BOOLEAN             Hdmi
  );

/**
  Gen2 PHY: reset, power-down, I2C configuration with Regs (slave
  PhyAddress), power-up, wait for the PHY PLL lock.
**/
EFI_STATUS
EFIAPI
DwHdmiPhyPowerOn (
  IN UINTN                  Base,
  IN UINT8                  PhyAddress,
  IN CONST DW_HDMI_PHY_REG  *Regs,
  IN UINTN                  Count
  );

VOID
EFIAPI
DwHdmiSetAvMute (
  IN UINTN    Base,
  IN BOOLEAN  Mute
  );

/**
  Debug: replace the video with a solid colour (0x00RRGGBB), or stop doing
  so (Force = FALSE).
**/
VOID
EFIAPI
DwHdmiForceColor (
  IN UINTN    Base,
  IN BOOLEAN  Force,
  IN UINT32   Rgb
  );

#endif // DW_HDMI_LIB_H_
