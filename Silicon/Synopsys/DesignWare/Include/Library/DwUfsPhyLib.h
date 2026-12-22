/** @file
  Synopsys DesignWare UFS host (UniPro + RMMI M-PHY) bring-up helpers.

  Built on EDKII_UFS_HC_DRIVER_INTERFACE: a platform's
  EDKII_UFS_HC_PLATFORM_PROTOCOL callback calls DwUfsMphyConfig() in
  EdkiiUfsHcPreLinkStartup and DwUfsPostLinkStartup() in
  EdkiiUfsHcPostLinkStartup. Integration-specific steps (PHY reset release,
  SRAM handshake, which live outside the DWC registers) are hooks.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef DW_UFS_PHY_LIB_H_
#define DW_UFS_PHY_LIB_H_

#include <Uefi.h>
#include <Protocol/UfsHostControllerPlatform.h>

//
// UniPro / DWC vendor-specific MIB attributes.
//
#define DW_UFS_T_CONNECTIONSTATE           0x4020
#define DW_UFS_T_CPORTFLAGS                0x4025
#define DW_UFS_VS_POWERSTATE               0xD083
#define DW_UFS_VS_MPHYCFGUPDT              0xD085
#define DW_UFS_VS_DEBUGSAVECONFIGTIME      0xD0A0
#define DW_UFS_VS_MPHYDISABLE              0xD0C1
#define DW_UFS_VS_CLKMUXSWITCHINGTIMER     0xD0FB
#define DW_UFS_VS_POWERSTATE_LINK_UP       2

typedef
EFI_STATUS
(EFIAPI *DW_UFS_HOOK)(
  IN VOID  *Context
  );

typedef struct {
  UINT8          Lanes;                // 1 or 2
  BOOLEAN        HsRateA;              // TRUE: CBRATESEL = rate A
  UINT8          CoarseTuneRateA;      // 0: keep reset value
  UINT8          CoarseTuneRateB;      // 0: keep reset value
  UINT8          AttIdacOffset[2];     // per lane; 0: keep reset value
  UINT8          CtleIdacOffset[2];
  DW_UFS_HOOK    ReleasePhyReset;      // de-assert PHY reset, wait SRAM init done
  DW_UFS_HOOK    SramExtLoadDone;      // signal "SRAM external load done"
  VOID           *Context;
} DW_UFS_MPHY_CONFIG;

EFI_STATUS
EFIAPI
DwUfsDmeSet (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT16                         Attribute,
  IN UINT16                         Selector,
  IN UINT32                         Value
  );

EFI_STATUS
EFIAPI
DwUfsDmeGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT16                         Attribute,
  IN  UINT16                         Selector,
  OUT UINT32                         *Value
  );

/**
  Read/write a register of the M-PHY's control register (CR) space.
**/
EFI_STATUS
EFIAPI
DwUfsCrRead (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT16                         Address,
  OUT UINT16                         *Value
  );

EFI_STATUS
EFIAPI
DwUfsCrWrite (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT16                         Address,
  IN UINT16                         Value
  );

/**
  RMMI M-PHY start-up sequence (DWC "startup sequence" steps 8-29), to be
  run before DME_LINKSTARTUP.
**/
EFI_STATUS
EFIAPI
DwUfsMphyConfig (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN CONST DW_UFS_MPHY_CONFIG       *Config
  );

/**
  Switch the link to FAST mode (HS) at the highest gear both sides support,
  capped at MaxGear, on all connected lanes. Standard UniPro power mode
  change (as Linux ufshcd_change_power_mode), plus PA_TxHsAdaptType for
  HS-G4 and above.

  @param[in] MaxGear  Host limit (1..5).
  @param[in] HsRateA  TRUE: HS series A, FALSE: series B (must match the
                      PHY rate set up by DwUfsMphyConfig).
**/
EFI_STATUS
EFIAPI
DwUfsChangePowerMode (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN UINT8                          MaxGear,
  IN BOOLEAN                        HsRateA
  );

EFI_STATUS
EFIAPI
DwUfsDmePeerGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs,
  IN  UINT16                         Attribute,
  IN  UINT16                         Selector,
  OUT UINT32                         *Value
  );

/**
  After DME_LINKSTARTUP: check the link is up and open CPort 0.
**/
EFI_STATUS
EFIAPI
DwUfsPostLinkStartup (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *Ufs
  );

#endif // DW_UFS_PHY_LIB_H_
