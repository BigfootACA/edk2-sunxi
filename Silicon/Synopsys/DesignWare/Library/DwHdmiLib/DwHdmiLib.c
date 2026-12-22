/** @file
  Synopsys DesignWare HDMI TX controller, generic part (see DwHdmiLib.h).

  Register map and sequences: Synopsys DWC HDMI TX databook as used by
  Linux drivers/gpu/drm/bridge/synopsys/dw-hdmi.c and the Allwinner BSP
  lowlevel_hdmi20 (dw_fc.c, dw_avp.c, dw_mc.c, dw_phy.c, dw_i2cm.c).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/DwHdmiLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

//
// Interrupt handler
//
#define IH_PHY_STAT0            0x0104
#define IH_I2CM_STAT0           0x0105
#define   IH_I2CM_ERROR           BIT0
#define   IH_I2CM_DONE            BIT1
#define IH_I2CMPHY_STAT0        0x0108
#define   IH_I2CMPHY_ERROR        BIT0
#define   IH_I2CMPHY_DONE         BIT1
#define IH_MUTE                 0x01FF

//
// Video sampler
//
#define TX_INVID0               0x0200
#define TX_INSTUFFING           0x0201
#define TX_GYDATA0              0x0202     // .. TX_BCBDATA1 0x0207

//
// Video packetizer
//
#define VP_PR_CD                0x0801
#define VP_STUFF                0x0802
#define VP_REMAP                0x0803
#define VP_CONF                 0x0804

//
// Frame composer
//
#define FC_INVIDCONF            0x1000
#define   INVIDCONF_VSYNC_HIGH    BIT6
#define   INVIDCONF_HSYNC_HIGH    BIT5
#define   INVIDCONF_DE_HIGH       BIT4
#define   INVIDCONF_HDMI          BIT3      // DVI_MODEZ
#define FC_INHACTV0             0x1001
#define FC_INHBLANK0            0x1003
#define FC_INVACTV0             0x1005
#define FC_INVBLANK             0x1007
#define FC_HSYNCINDELAY0        0x1008
#define FC_HSYNCINWIDTH0        0x100A
#define FC_VSYNCINDELAY         0x100C
#define FC_VSYNCINWIDTH         0x100D
#define FC_CTRLDUR              0x1011
#define FC_EXCTRLDUR            0x1012
#define FC_EXCTRLSPAC           0x1013
#define FC_CH0PREAM             0x1014
#define FC_CH1PREAM             0x1015
#define FC_CH2PREAM             0x1016
#define FC_GCP                  0x1018
#define   GCP_CLEAR_AVMUTE        BIT0
#define   GCP_SET_AVMUTE          BIT1
#define   GCP_DEFAULT_PHASE       BIT2
#define FC_AVICONF0             0x1019
#define FC_AVICONF1             0x101A
#define FC_AVICONF2             0x101B
#define FC_AVIVID               0x101C
#define FC_VSDPAYLOAD           0x10B3
#define FC_PRCONF               0x10E0
#define FC_SCRAMBLER_CTRL       0x10E1
#define FC_DBGFORCE             0x1200
#define FC_DBGTMDS0             0x1219     // B, then G (0x121A), R (0x121B)

//
// PHY
//
#define PHY_CONF0               0x3000
#define   CONF0_ENHPDRXSENSE      BIT2
#define   CONF0_TXPWRON           BIT3
#define   CONF0_PDDQ              BIT4
#define   CONF0_SVSRET            BIT5
#define   CONF0_ENTMDS            BIT6
#define   CONF0_PDZ               BIT7
#define PHY_STAT0               0x3004
#define   STAT0_TX_PHY_LOCK       BIT0
#define   STAT0_HPD               BIT1
#define PHY_I2CM_SLAVE          0x3020
#define PHY_I2CM_ADDRESS        0x3021
#define PHY_I2CM_DATAO_1        0x3022
#define PHY_I2CM_DATAO_0        0x3023
#define PHY_I2CM_OPERATION      0x3026
#define   PHY_I2CM_WRITE          0x10
#define JTAG_PHY_CONFIG         0x3034
#define   JTAG_PHY_I2C            0x10

//
// Main controller
//
#define MC_CLKDIS               0x4001
#define   CLKDIS_ON_VIDEO         0x6C      // pixel, TMDS, CSC on; prep, audio, CEC, HDCP off
#define MC_SWRSTZREQ            0x4002
#define   SWRSTZ_TMDS             0xFD
#define MC_FLOWCTRL             0x4004
#define MC_PHYRSTZ              0x4005

//
// DDC I2C master
//
#define I2CM_SLAVE              0x7E00
#define I2CM_ADDRESS            0x7E01
#define I2CM_OPERATION          0x7E04
#define   I2CM_RD8                0x04
#define   I2CM_RD8_EXT            0x08
#define I2CM_DIV                0x7E07
#define I2CM_SEGADDR            0x7E08
#define I2CM_SOFTRSTZ           0x7E09
#define I2CM_SEGPTR             0x7E0A
#define I2CM_SS_SCL_HCNT_1      0x7E0B
#define I2CM_SS_SCL_HCNT_0      0x7E0C
#define I2CM_SS_SCL_LCNT_1      0x7E0D
#define I2CM_SS_SCL_LCNT_0      0x7E0E
#define I2CM_READ_BUFF0         0x7E20

#define DDC_EDID_ADDRESS        0x50
#define DDC_SEGMENT_ADDRESS     0x30

#define R8(B, O)      MmioRead8 ((B) + (O))
#define W8(B, O, V)   MmioWrite8 ((B) + (O), (UINT8)(V))
#define M8(B, O, C, S)  W8 (B, O, (R8 (B, O) & ~(UINT8)(C)) | (UINT8)(S))

STATIC
VOID
W16Pair (
  IN UINTN   Base,
  IN UINTN   Low,
  IN UINT16  Value
  )
{
  W8 (Base, Low, Value & 0xFF);
  W8 (Base, Low + 1, Value >> 8);
}

/**
  Wait for a non-zero interrupt status, clear it.
  @return The status, 0 on timeout.
**/
STATIC
UINT8
WaitStatus (
  IN UINTN  Base,
  IN UINTN  Reg,
  IN UINTN  TimeoutUs
  )
{
  UINTN  Us;
  UINT8  Status;

  for (Us = 0; Us < TimeoutUs; Us += 10) {
    Status = R8 (Base, Reg);
    if (Status != 0) {
      W8 (Base, Reg, Status);
      return Status;
    }

    MicroSecondDelay (10);
  }

  return 0;
}

VOID
EFIAPI
DwHdmiInit (
  IN UINTN   Base,
  IN UINT32  SfrKhz
  )
{
  UINT32  Low;
  UINT32  High;

  W8 (Base, IH_MUTE, 0x03);                 // polled: no interrupt outputs
  M8 (Base, PHY_CONF0, 0, CONF0_ENHPDRXSENSE);

  //
  // DDC at about 50 kHz standard mode (SCL low 10.2 us, high 9.2 us).
  //
  Low  = (SfrKhz * 10204 + 999999) / 1000000;
  High = (SfrKhz * 9184 + 999999) / 1000000;
  W8 (Base, I2CM_SOFTRSTZ, 0);
  W8 (Base, I2CM_DIV, 0);
  W8 (Base, I2CM_SS_SCL_LCNT_1, Low >> 8);
  W8 (Base, I2CM_SS_SCL_LCNT_0, Low);
  W8 (Base, I2CM_SS_SCL_HCNT_1, High >> 8);
  W8 (Base, I2CM_SS_SCL_HCNT_0, High);
}

BOOLEAN
EFIAPI
DwHdmiHotPlug (
  IN UINTN  Base
  )
{
  return (R8 (Base, PHY_STAT0) & STAT0_HPD) != 0;
}

EFI_STATUS
EFIAPI
DwHdmiReadEdid (
  IN  UINTN  Base,
  IN  UINTN  Block,
  OUT UINT8  *Buffer
  )
{
  UINTN  Chunk;
  UINTN  Byte;
  UINTN  Try;
  UINT8  Status;

  W8 (Base, IH_I2CM_STAT0, 0xFF);
  W8 (Base, I2CM_SLAVE, DDC_EDID_ADDRESS);
  if (Block >= 2) {
    W8 (Base, I2CM_SEGADDR, DDC_SEGMENT_ADDRESS);
    W8 (Base, I2CM_SEGPTR, Block >> 1);
  }

  for (Chunk = 0; Chunk < 16; Chunk++) {
    for (Try = 0; ; Try++) {
      W8 (Base, I2CM_ADDRESS, (Block & 1) * 128 + Chunk * 8);
      W8 (Base, I2CM_OPERATION, (Block >= 2) ? I2CM_RD8_EXT : I2CM_RD8);
      Status = WaitStatus (Base, IH_I2CM_STAT0, 20 * 1000);
      if ((Status & IH_I2CM_DONE) != 0) {
        break;
      }

      if (Try == 4) {
        return (Status == 0) ? EFI_TIMEOUT : EFI_DEVICE_ERROR;
      }
    }

    for (Byte = 0; Byte < 8; Byte++) {
      Buffer[Chunk * 8 + Byte] = R8 (Base, I2CM_READ_BUFF0 + Byte);
    }
  }

  return EFI_SUCCESS;
}

VOID
EFIAPI
DwHdmiSetAvMute (
  IN UINTN    Base,
  IN BOOLEAN  Mute
  )
{
  M8 (Base, FC_GCP, GCP_SET_AVMUTE | GCP_CLEAR_AVMUTE, Mute ? GCP_SET_AVMUTE : GCP_CLEAR_AVMUTE);
}

VOID
EFIAPI
DwHdmiForceColor (
  IN UINTN    Base,
  IN BOOLEAN  Force,
  IN UINT32   Rgb
  )
{
  W8 (Base, FC_DBGTMDS0, Rgb);
  W8 (Base, FC_DBGTMDS0 + 1, Rgb >> 8);
  W8 (Base, FC_DBGTMDS0 + 2, Rgb >> 16);
  W8 (Base, FC_DBGFORCE, Force ? 1 : 0);
}

VOID
EFIAPI
DwHdmiSetMode (
  IN UINTN               Base,
  IN CONST DW_HDMI_MODE  *Mode,
  IN BOOLEAN             Hdmi
  )
{
  UINT8  Conf;

  //
  // AV mute and PHY standby while the timing changes.
  //
  if (Hdmi) {
    DwHdmiSetAvMute (Base, TRUE);
  }

  M8 (Base, PHY_CONF0, CONF0_PDZ | CONF0_ENTMDS | CONF0_TXPWRON, CONF0_PDDQ);

  Conf = INVIDCONF_DE_HIGH | (Hdmi ? INVIDCONF_HDMI : 0) |
         (Mode->VSyncPositive ? INVIDCONF_VSYNC_HIGH : 0) | (Mode->HSyncPositive ? INVIDCONF_HSYNC_HIGH : 0);
  W8 (Base, FC_INVIDCONF, Conf);
  W16Pair (Base, FC_INHACTV0, Mode->HActive);
  W16Pair (Base, FC_INHBLANK0, Mode->HFrontPorch + Mode->HSync + Mode->HBackPorch);
  W16Pair (Base, FC_INVACTV0, Mode->VActive);
  W8 (Base, FC_INVBLANK, Mode->VFrontPorch + Mode->VSync + Mode->VBackPorch);
  W16Pair (Base, FC_HSYNCINDELAY0, Mode->HFrontPorch);
  W16Pair (Base, FC_HSYNCINWIDTH0, Mode->HSync);
  W8 (Base, FC_VSYNCINDELAY, Mode->VFrontPorch);
  W8 (Base, FC_VSYNCINWIDTH, Mode->VSync);
  W8 (Base, FC_CTRLDUR, 12);
  W8 (Base, FC_EXCTRLDUR, 32);
  W8 (Base, FC_EXCTRLSPAC, 1);
  W8 (Base, FC_CH0PREAM, 0x0B);
  W8 (Base, FC_CH1PREAM, 0x16);
  W8 (Base, FC_CH2PREAM, 0x21);
  W8 (Base, FC_PRCONF, 0x10);               // no pixel repetition

  //
  // 24 bit RGB straight through: packetizer bypass, no CSC.
  //
  W8 (Base, VP_PR_CD, 0x40);
  W8 (Base, VP_STUFF, 0x07);
  W8 (Base, VP_REMAP, 0x00);
  W8 (Base, VP_CONF, 0x47);
  W8 (Base, MC_FLOWCTRL, 0x00);
  W8 (Base, TX_INVID0, 0x01);
  W8 (Base, TX_INSTUFFING, 0x07);
  for (UINTN Reg = TX_GYDATA0; Reg <= TX_GYDATA0 + 5; Reg++) {
    W8 (Base, Reg, 0);
  }

  if (Hdmi) {
    //
    // AVI: RGB, active format = picture, full range (the DE scans out full
    // range RGB).
    //
    W8 (Base, FC_VSDPAYLOAD, 0);
    W8 (Base, FC_AVICONF0, 0x40);
    W8 (Base, FC_AVICONF1, 0xA8);
    W8 (Base, FC_AVICONF2, 0x08);
    W8 (Base, FC_AVIVID, Mode->Vic);
    M8 (Base, FC_GCP, GCP_DEFAULT_PHASE, 0);
  }

  W8 (Base, MC_CLKDIS, CLKDIS_ON_VIDEO);
  W8 (Base, FC_SCRAMBLER_CTRL, 0);
  W8 (Base, MC_SWRSTZREQ, SWRSTZ_TMDS);
  W8 (Base, FC_INVIDCONF, Conf);            // the TMDS reset wants a rewrite
}

STATIC
EFI_STATUS
PhyWrite (
  IN UINTN   Base,
  IN UINT8   Reg,
  IN UINT16  Value
  )
{
  UINT8  Status;

  W8 (Base, IH_I2CMPHY_STAT0, 0xFF);
  W8 (Base, PHY_I2CM_ADDRESS, Reg);
  W8 (Base, PHY_I2CM_DATAO_1, Value >> 8);
  W8 (Base, PHY_I2CM_DATAO_0, Value);
  W8 (Base, PHY_I2CM_OPERATION, PHY_I2CM_WRITE);
  Status = WaitStatus (Base, IH_I2CMPHY_STAT0, 5 * 1000);
  return ((Status & IH_I2CMPHY_DONE) != 0) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
EFIAPI
DwHdmiPhyPowerOn (
  IN UINTN                  Base,
  IN UINT8                  PhyAddress,
  IN CONST DW_HDMI_PHY_REG  *Regs,
  IN UINTN                  Count
  )
{
  UINTN       Index;
  UINTN       Us;
  EFI_STATUS  Status;

  W8 (Base, MC_PHYRSTZ, 1);                 // gen2: active high
  M8 (Base, PHY_CONF0, CONF0_TXPWRON, CONF0_PDDQ);
  M8 (Base, PHY_CONF0, CONF0_SVSRET, 0);
  MicroSecondDelay (5);
  M8 (Base, PHY_CONF0, 0, CONF0_SVSRET);
  W8 (Base, MC_PHYRSTZ, 0);

  W8 (Base, JTAG_PHY_CONFIG, JTAG_PHY_I2C);
  W8 (Base, PHY_I2CM_SLAVE, PhyAddress);
  for (Index = 0; Index < Count; Index++) {
    Status = PhyWrite (Base, Regs[Index].Reg, Regs[Index].Value);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "DwHdmi: PHY register 0x%02x: %r\n", Regs[Index].Reg, Status));
      return Status;
    }
  }

  M8 (Base, PHY_CONF0, CONF0_PDDQ, CONF0_TXPWRON);
  for (Us = 0; Us < 50 * 1000; Us += 10) {
    if ((R8 (Base, PHY_STAT0) & STAT0_TX_PHY_LOCK) != 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}
