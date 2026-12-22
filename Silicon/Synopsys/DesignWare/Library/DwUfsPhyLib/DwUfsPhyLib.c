/** @file
  Synopsys DesignWare UFS host (UniPro + RMMI M-PHY) bring-up helpers.

  Sequence and attribute values follow the DWC UFS M-PHY start-up sequence
  as implemented by the vendor BSP for the Allwinner A733 integration
  (radxa/allwinner-bsp drivers/ufs/sunxi-ufs-platform.c, tc-dwc.h).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DwUfsPhyLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define UIC_DME_GET       0x01
#define UIC_DME_SET       0x02
#define UIC_DME_PEER_GET  0x03

//
// UniPro PHY adapter / DME attributes (UniPro 1.8, Linux unipro.h)
//
#define PA_ACTIVETXDATALANES       0x1560
#define PA_CONNECTEDTXDATALANES    0x1561
#define PA_TXGEAR                  0x1568
#define PA_TXTERMINATION           0x1569
#define PA_HSSERIES                0x156A
#define PA_PWRMODE                 0x1571
#define PA_ACTIVERXDATALANES       0x1580
#define PA_CONNECTEDRXDATALANES    0x1581
#define PA_RXGEAR                  0x1583
#define PA_RXTERMINATION           0x1584
#define PA_MAXRXHSGEAR             0x1587
#define PA_PWRMODEUSERDATA0        0x15B0
#define PA_TXHSADAPTTYPE           0x15D4
#define DME_LOCALFC0PROTTIMEOUT    0xD041
#define DME_LOCALTC0REPLAYTIMEOUT  0xD042
#define DME_LOCALAFC0REQTIMEOUT    0xD043

#define PA_INITIAL_ADAPT  1
#define PA_NO_ADAPT       3
#define PA_HS_MODE_A      1
#define PA_HS_MODE_B      2
#define FAST_MODE         1

//
// UFSHCI registers
//
#define UFSHCI_IS          0x20
#define   UFSHCI_IS_UPMS   BIT4
#define UFSHCI_HCS         0x30
#define   UFSHCI_HCS_UPMCRS(x)  (((x) >> 8) & 0x7)
#define   UPMCRS_PWR_LOCAL      1

//
// RMMI / clock-block attributes
//
#define RMMI_RXSQCONTROL           0x8009
#define RMMI_RXRHOLDCTRLOPT        0x8013
#define CBRATSEL                   0x8114
#define CBC_REG_ADDR_LSB           0x8116
#define CBC_REG_ADDR_MSB           0x8117
#define CBC_REG_WR_LSB             0x8118
#define CBC_REG_WR_MSB             0x8119
#define CBC_REG_RD_LSB             0x811A
#define CBC_REG_RD_MSB             0x811B
#define CBC_REG_RD_WR_SEL          0x811C
#define RMMI_CBCRCTRL              0x811F
#define RMMI_CBREFCLKCTRL2         0x8132
#define EXT_COARSE_TUNE_RATEA      0x814D
#define EXT_COARSE_TUNE_RATEB      0x814E

#define SELIND_LN0_RX  0x04
#define SELIND_LN1_RX  0x05

//
// M-PHY CR registers
//
#define MPLL_PWR_CTL_CAL_CTRL                0x0020
#define MPLL_SKIPCAL_COARSE_TUNE             0x0028
#define RAWAONLANEN_DIG_AFE_ATT_IDAC_OFST0   0x4000
#define RAWAONLANEN_DIG_AFE_CTLE_IDAC_OFST0  0x4001
#define RAWAONLANEN_DIG_FAST_FLAGS0          0x401C
#define RAWAONLANEN_DIG_RX_ADPT_DFE_TAP3_0   0x401E
#define RAWAONLANEN_DIG_AFE_ATT_IDAC_OFST1   0x4100
#define RAWAONLANEN_DIG_AFE_CTLE_IDAC_OFST1  0x4101
#define RAWAONLANEN_DIG_FAST_FLAGS1          0x411C
#define RAWAONLANEN_DIG_RX_ADPT_DFE_TAP3_1   0x411E
#define RAWAONLANEN_DIG_MPLLA_COARSE_TUNE    0x7014
#define RAWMEM_DIG_RAM_CMN0_B0_R0            0xC000

STATIC
EFI_STATUS
DmeCommand (
  IN     EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN     UINT32                         Opcode,
  IN     UINT16                         Attribute,
  IN     UINT16                         Selector,
  IN OUT UINT32                         *Value
  )
{
  EDKII_UIC_COMMAND  Cmd;
  EFI_STATUS         Status;

  Cmd.Opcode = Opcode;
  Cmd.Arg1   = ((UINT32)Attribute << 16) | Selector;
  Cmd.Arg2   = 0;                    // normal (non-static) attribute
  Cmd.Arg3   = (Opcode == UIC_DME_SET) ? *Value : 0;
  Status     = Ufs->UfsExecUicCommand (Ufs, &Cmd);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DwUfs: DME_%a 0x%04x[%u]: %r (result 0x%x)\n",
      (Opcode == UIC_DME_SET) ? "SET" : "GET", Attribute, Selector, Status, Cmd.Arg2 & 0xFF));
    return Status;
  }

  if ((Opcode == UIC_DME_GET) || (Opcode == UIC_DME_PEER_GET)) {
    *Value = Cmd.Arg3;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
DwUfsDmeSet (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT16                         Attribute,
  IN UINT16                         Selector,
  IN UINT32                         Value
  )
{
  return DmeCommand (Ufs, UIC_DME_SET, Attribute, Selector, &Value);
}

EFI_STATUS
EFIAPI
DwUfsDmeGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT16                         Attribute,
  IN  UINT16                         Selector,
  OUT UINT32                         *Value
  )
{
  return DmeCommand (Ufs, UIC_DME_GET, Attribute, Selector, Value);
}

EFI_STATUS
EFIAPI
DwUfsDmePeerGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT16                         Attribute,
  IN  UINT16                         Selector,
  OUT UINT32                         *Value
  )
{
  return DmeCommand (Ufs, UIC_DME_PEER_GET, Attribute, Selector, Value);
}

EFI_STATUS
EFIAPI
DwUfsCrRead (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT16                         Address,
  OUT UINT16                         *Value
  )
{
  EFI_STATUS  Status;
  UINT32      Lsb;
  UINT32      Msb;

  Status = DwUfsDmeSet (Ufs, CBC_REG_ADDR_LSB, 0, Address & 0xFF);
  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, CBC_REG_ADDR_MSB, 0, (Address >> 8) & 0xFF);
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, CBC_REG_RD_WR_SEL, 0, 0);          // read
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, DW_UFS_VS_MPHYCFGUPDT, 0, 1);
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeGet (Ufs, CBC_REG_RD_LSB, 0, &Lsb);
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeGet (Ufs, CBC_REG_RD_MSB, 0, &Msb);
  }

  if (!EFI_ERROR (Status)) {
    *Value = (UINT16)(((Msb & 0xFF) << 8) | (Lsb & 0xFF));
  }

  return Status;
}

EFI_STATUS
EFIAPI
DwUfsCrWrite (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT16                         Address,
  IN UINT16                         Value
  )
{
  EFI_STATUS  Status;

  Status = DwUfsDmeSet (Ufs, CBC_REG_ADDR_LSB, 0, Address & 0xFF);
  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, CBC_REG_ADDR_MSB, 0, (Address >> 8) & 0xFF);
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, CBC_REG_WR_LSB, 0, Value & 0xFF);
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, CBC_REG_WR_MSB, 0, (Value >> 8) & 0xFF);
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, CBC_REG_RD_WR_SEL, 0, 1);          // write
  }

  if (!EFI_ERROR (Status)) {
    Status = DwUfsDmeSet (Ufs, DW_UFS_VS_MPHYCFGUPDT, 0, 1);
  }

  return Status;
}

#define CHECK(Expr)                                                     \
  do {                                                                  \
    Status = (Expr);                                                    \
    if (EFI_ERROR (Status)) {                                           \
      DEBUG ((DEBUG_ERROR, "DwUfs: %a: line %d: %r\n", __func__, __LINE__, Status)); \
      return Status;                                                    \
    }                                                                   \
  } while (FALSE)

EFI_STATUS
EFIAPI
DwUfsMphyConfig (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN CONST DW_UFS_MPHY_CONFIG       *Config
  )
{
  EFI_STATUS  Status;
  UINT16      Value;
  UINT16      CoarseTune;
  BOOLEAN     AfeCal;

  //
  // Steps 8b-14: clock block and RX settings, with the PHY still in reset.
  //
  CHECK (DwUfsDmeSet (Ufs, CBRATSEL, 0, Config->HsRateA ? 0 : 1));
  CHECK (DwUfsDmeSet (Ufs, RMMI_CBREFCLKCTRL2, 0, 0x90));
  CHECK (DwUfsDmeSet (Ufs, RMMI_RXSQCONTROL, SELIND_LN0_RX, 0x01));
  CHECK (DwUfsDmeSet (Ufs, RMMI_RXRHOLDCTRLOPT, SELIND_LN0_RX, 0x02));
  if (Config->Lanes > 1) {
    CHECK (DwUfsDmeSet (Ufs, RMMI_RXSQCONTROL, SELIND_LN1_RX, 0x01));
    CHECK (DwUfsDmeSet (Ufs, RMMI_RXRHOLDCTRLOPT, SELIND_LN1_RX, 0x02));
  }

  CHECK (DwUfsDmeSet (Ufs, EXT_COARSE_TUNE_RATEA, 0, (Config->CoarseTuneRateA != 0) ? Config->CoarseTuneRateA : 0x02));
  CHECK (DwUfsDmeSet (Ufs, EXT_COARSE_TUNE_RATEB, 0, (Config->CoarseTuneRateB != 0) ? Config->CoarseTuneRateB : 0x80));
  CHECK (DwUfsDmeSet (Ufs, RMMI_CBCRCTRL, 0, 0x01));
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_VS_MPHYCFGUPDT, 0, 0x01));

  //
  // Steps 15-16: release the PHY, wait for its SRAM to initialize.
  //
  CHECK (Config->ReleasePhyReset (Config->Context));

  //
  // Step 17: SRAM access sanity check (read back and rewrite one word).
  //
  CHECK (DwUfsCrRead (Ufs, RAWMEM_DIG_RAM_CMN0_B0_R0 + 2, &Value));
  CHECK (DwUfsCrWrite (Ufs, RAWMEM_DIG_RAM_CMN0_B0_R0 + 2, Value));

  //
  // Steps 18-19: PLL coarse tune from calibration, if any.
  //
  CoarseTune = (Config->CoarseTuneRateB != 0) ? Config->CoarseTuneRateB : Config->CoarseTuneRateA;
  if (CoarseTune != 0) {
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_MPLLA_COARSE_TUNE, CoarseTune));
    CHECK (DwUfsCrWrite (Ufs, MPLL_SKIPCAL_COARSE_TUNE, CoarseTune));
  }

  //
  // Step 20: AFE fast flags.
  //
  CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_FAST_FLAGS0, 0x0004));
  CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_FAST_FLAGS1, 0x0004));

  //
  // Steps 21-23: AFE calibration words (all four must be present).
  //
  AfeCal = (Config->AttIdacOffset[0] != 0) && (Config->AttIdacOffset[1] != 0) &&
           (Config->CtleIdacOffset[0] != 0) && (Config->CtleIdacOffset[1] != 0);
  if (AfeCal) {
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_AFE_ATT_IDAC_OFST0, Config->AttIdacOffset[0]));
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_AFE_ATT_IDAC_OFST1, Config->AttIdacOffset[1]));
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_AFE_CTLE_IDAC_OFST0, Config->CtleIdacOffset[0]));
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_AFE_CTLE_IDAC_OFST1, Config->CtleIdacOffset[1]));
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_RX_ADPT_DFE_TAP3_0, 0x0A00));
    CHECK (DwUfsCrWrite (Ufs, RAWAONLANEN_DIG_RX_ADPT_DFE_TAP3_1, 0x0A00));
  }

  if (CoarseTune == 0) {
    CHECK (DwUfsCrWrite (Ufs, MPLL_PWR_CTL_CAL_CTRL, 0x0008));    // PLL auto calibration
  }

  //
  // Steps 24-25: start the PHY firmware, apply the configuration.
  //
  CHECK (Config->SramExtLoadDone (Config->Context));
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_VS_MPHYCFGUPDT, 0, 0x01));

  //
  // Steps 26-29.
  //
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_VS_MPHYDISABLE, 0, 0x00));
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_VS_DEBUGSAVECONFIGTIME, 0, 0x1B));
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_VS_CLKMUXSWITCHINGTIMER, 0, 0x0A));

  DEBUG ((DEBUG_INFO, "DwUfs: M-PHY configured (%u lane%a, rate %c, coarse tune 0x%x, AFE cal %a)\n",
    Config->Lanes, (Config->Lanes > 1) ? "s" : "", Config->HsRateA ? 'A' : 'B', CoarseTune,
    AfeCal ? "efuse" : "default"));
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
DwUfsPostLinkStartup (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs
  )
{
  EFI_STATUS  Status;
  UINT32      Value;

  CHECK (DwUfsDmeGet (Ufs, DW_UFS_VS_POWERSTATE, 0, &Value));
  if (Value != DW_UFS_VS_POWERSTATE_LINK_UP) {
    DEBUG ((DEBUG_ERROR, "DwUfs: link not up (VS_PowerState %u)\n", Value));
    return EFI_DEVICE_ERROR;
  }

  CHECK (DwUfsDmeSet (Ufs, DW_UFS_T_CONNECTIONSTATE, 0, 0));
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_T_CPORTFLAGS, 0, 0x6));
  CHECK (DwUfsDmeSet (Ufs, DW_UFS_T_CONNECTIONSTATE, 0, 1));
  CHECK (DwUfsDmeGet (Ufs, DW_UFS_T_CONNECTIONSTATE, 0, &Value));
  if (Value != 1) {
    DEBUG ((DEBUG_ERROR, "DwUfs: CPort 0 did not connect\n"));
    return EFI_DEVICE_ERROR;
  }

  DEBUG ((DEBUG_INFO, "DwUfs: link up, CPort 0 connected\n"));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
HcRead32 (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT64                         Offset,
  OUT UINT32                         *Value
  )
{
  return Ufs->UfsHcProtocol->Read (Ufs->UfsHcProtocol, EfiUfsHcWidthUint32, Offset, 1, Value);
}

STATIC
EFI_STATUS
HcWrite32 (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT64                         Offset,
  IN UINT32                         Value
  )
{
  return Ufs->UfsHcProtocol->Write (Ufs->UfsHcProtocol, EfiUfsHcWidthUint32, Offset, 1, &Value);
}

EFI_STATUS
EFIAPI
DwUfsChangePowerMode (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT8                          MaxGear,
  IN BOOLEAN                        HsRateA
  )
{
  EFI_STATUS  Status;
  UINT32      RxLanes;
  UINT32      TxLanes;
  UINT32      RxGear;
  UINT32      TxGear;
  UINT32      Value;
  UINTN       Ms;

  //
  // What both ends can do: connected lanes, local RX gear (what we can
  // receive) and the peer's RX gear (what we may transmit).
  //
  CHECK (DwUfsDmeGet (Ufs, PA_CONNECTEDRXDATALANES, 0, &RxLanes));
  CHECK (DwUfsDmeGet (Ufs, PA_CONNECTEDTXDATALANES, 0, &TxLanes));
  CHECK (DwUfsDmeGet (Ufs, PA_MAXRXHSGEAR, 0, &RxGear));
  CHECK (DwUfsDmePeerGet (Ufs, PA_MAXRXHSGEAR, 0, &TxGear));
  RxGear = MIN (RxGear, MaxGear);
  TxGear = MIN (TxGear, MaxGear);
  if ((RxLanes == 0) || (TxLanes == 0) || (RxGear == 0) || (TxGear == 0)) {
    DEBUG ((DEBUG_ERROR, "DwUfs: no HS capability (lanes %u/%u, gear %u/%u)\n", RxLanes, TxLanes, RxGear, TxGear));
    return EFI_UNSUPPORTED;
  }

  CHECK (DwUfsDmeSet (Ufs, PA_TXHSADAPTTYPE, 0, (TxGear >= 4) ? PA_INITIAL_ADAPT : PA_NO_ADAPT));

  CHECK (DwUfsDmeSet (Ufs, PA_RXGEAR, 0, RxGear));
  CHECK (DwUfsDmeSet (Ufs, PA_ACTIVERXDATALANES, 0, RxLanes));
  CHECK (DwUfsDmeSet (Ufs, PA_RXTERMINATION, 0, 1));
  CHECK (DwUfsDmeSet (Ufs, PA_TXGEAR, 0, TxGear));
  CHECK (DwUfsDmeSet (Ufs, PA_ACTIVETXDATALANES, 0, TxLanes));
  CHECK (DwUfsDmeSet (Ufs, PA_TXTERMINATION, 0, 1));
  CHECK (DwUfsDmeSet (Ufs, PA_HSSERIES, 0, HsRateA ? PA_HS_MODE_A : PA_HS_MODE_B));

  //
  // Default UniPro timeouts for both ends (PA_PWRMODEUSERDATA0..5) and the
  // local DME copies, as Linux does unless a quirk says otherwise.
  //
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODEUSERDATA0 + 0, 0, 8191));    // DL_FC0ProtectionTimeOutVal
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODEUSERDATA0 + 1, 0, 65535));   // DL_TC0ReplayTimeOutVal
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODEUSERDATA0 + 2, 0, 32767));   // DL_AFC0ReqTimeOutVal
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODEUSERDATA0 + 3, 0, 8191));    // DL_FC1ProtectionTimeOutVal
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODEUSERDATA0 + 4, 0, 65535));   // DL_TC1ReplayTimeOutVal
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODEUSERDATA0 + 5, 0, 32767));   // DL_AFC1ReqTimeOutVal
  CHECK (DwUfsDmeSet (Ufs, DME_LOCALFC0PROTTIMEOUT, 0, 8191));
  CHECK (DwUfsDmeSet (Ufs, DME_LOCALTC0REPLAYTIMEOUT, 0, 65535));
  CHECK (DwUfsDmeSet (Ufs, DME_LOCALAFC0REQTIMEOUT, 0, 32767));

  //
  // Request FAST mode both ways; completion is signalled by IS.UPMS.
  //
  CHECK (HcWrite32 (Ufs, UFSHCI_IS, UFSHCI_IS_UPMS));
  CHECK (DwUfsDmeSet (Ufs, PA_PWRMODE, 0, (FAST_MODE << 4) | FAST_MODE));
  for (Ms = 0; Ms < 1000; Ms++) {
    CHECK (HcRead32 (Ufs, UFSHCI_IS, &Value));
    if ((Value & UFSHCI_IS_UPMS) != 0) {
      break;
    }

    gBS->Stall (1000);
  }

  CHECK (HcWrite32 (Ufs, UFSHCI_IS, UFSHCI_IS_UPMS));
  if (Ms == 1000) {
    DEBUG ((DEBUG_ERROR, "DwUfs: power mode change timed out\n"));
    return EFI_TIMEOUT;
  }

  CHECK (HcRead32 (Ufs, UFSHCI_HCS, &Value));
  if (UFSHCI_HCS_UPMCRS (Value) != UPMCRS_PWR_LOCAL) {
    DEBUG ((DEBUG_ERROR, "DwUfs: power mode change failed (UPMCRS %u)\n", UFSHCI_HCS_UPMCRS (Value)));
    return EFI_DEVICE_ERROR;
  }

  CHECK (DwUfsDmeGet (Ufs, PA_RXGEAR, 0, &RxGear));
  CHECK (DwUfsDmeGet (Ufs, PA_TXGEAR, 0, &TxGear));
  DEBUG ((DEBUG_INFO, "DwUfs: HS-G%u/G%u rate %c, %u/%u lanes (RX/TX)\n",
    RxGear, TxGear, HsRateA ? 'A' : 'B', RxLanes, TxLanes));
  return EFI_SUCCESS;
}
