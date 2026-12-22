/** @file
  Allwinner sun60i UFS glue: brings up clocks, resets and the wrapper
  registers around the Synopsys DesignWare UFS host, then hands the
  controller to the edk2 UFS stack (NonDiscoverable UFS -> UfsPciHcDxe ->
  UfsPassThruDxe) and drives the M-PHY start-up through
  EDKII_UFS_HC_PLATFORM_PROTOCOL + DwUfsPhyLib.

  Sequence from the vendor BSP (radxa/allwinner-bsp drivers/ufs/
  sunxi-ufs-platform.c: sunxi_ufs_sys_clk_init, sunxi_ufs_host_top_init,
  sunxi_ufs_device_reset, sunxi_ufs_rmmi_config, sunxi_ufs_pre_pwr_change).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DwUfsPhyLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/NonDiscoverableDevice.h>
#include <Protocol/UfsDeviceConfig.h>
#include <Protocol/UfsHostControllerPlatform.h>

//
// Allwinner wrapper registers in the UFS register window (BSP ufshci-sunxi.h).
//
#define UFS_HC_ENABLE_OFFSET        0x034
#define UFS_CFG                     0x200
#define   UFS_CFG_SRAM_INIT_DONE    BIT24
#define   UFS_CFG_SRAM_BYPASS       BIT20
#define   UFS_CFG_SRAM_EXT_LD_DONE  BIT19
#define   UFS_CFG_CFG_CLK_MASK      (0x3FU << 8)
#define   UFS_CFG_CFG_CLK_19_2M     (0x13U << 8)
#define   UFS_CFG_REF_UNIPRO_SEL    BIT5      // external reference for UniPro
#define   UFS_CFG_REF_APP_SEL       BIT4
#define   UFS_CFG_REF_CLK_EN_APP    BIT3
#define   UFS_CFG_HW_RST_N          BIT2      // device RST_n
#define   UFS_CFG_REF_FREQ_MASK     0x3U
#define   UFS_CFG_REF_FREQ_26M      0x1U
#define UFS_CLK_GATE                0x204
#define   UFS_CLK_GATE_CLK24M       BIT17
#define   UFS_CLK_GATE_MPHY_CFGCLK  BIT16
#define UFS_PPU_ACTIVE              0x32C
#define   UFS_PPU_ACTIVE_EN         BIT0

#define UFS_CFG_CLK_HZ  19200000ULL
#define UFS_AXI_CLK_HZ  200000000ULL

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,sunxi-ufs-v0",
  NULL
};

typedef struct {
  CONST VOID    *Fdt;
  CHAR8         Path[128];
  UINTN         Base;
  EFI_HANDLE    PlatformHandle;
  EFI_HANDLE    DeviceHandle;
  BOOLEAN       Initialized;
} SUN60I_UFS;

STATIC SUN60I_UFS  mUfs;
STATIC BOOLEAN     mHsRateA;

#define UFS_MAX_HS_GEAR  4     // vendor host_cap.hs_rx/tx_gear

STATIC
EFI_STATUS
Clock (
  IN CONST CHAR8  *Name,
  IN BOOLEAN      Enable
  )
{
  EFI_STATUS  Status;

  Status = FdtDeviceEnableClock (mUfs.Fdt, FdtPathOffset (mUfs.Fdt, mUfs.Path), Name, Enable);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: clock %a: %r\n", __func__, Name, Status));
  }

  return Status;
}

STATIC
EFI_STATUS
Reset (
  IN CONST CHAR8  *Name,
  IN BOOLEAN      Assert
  )
{
  EFI_STATUS  Status;

  Status = FdtDeviceSetReset (mUfs.Fdt, FdtPathOffset (mUfs.Fdt, mUfs.Path), Name, Assert);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: reset %a: %r\n", __func__, Name, Status));
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
ReleasePhyReset (
  IN VOID  *Context
  )
{
  UINTN       Us;
  EFI_STATUS  Status;

  Status = Reset ("phy_rst", FALSE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Us = 0; Us < 10000; Us += 10) {
    if ((MmioRead32 (mUfs.Base + UFS_CFG) & UFS_CFG_SRAM_INIT_DONE) != 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  DEBUG ((DEBUG_ERROR, "%a: M-PHY SRAM init timeout (UFS_CFG 0x%x)\n", __func__, MmioRead32 (mUfs.Base + UFS_CFG)));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
EFIAPI
SramExtLoadDone (
  IN VOID  *Context
  )
{
  MmioOr32 (mUfs.Base + UFS_CFG, UFS_CFG_SRAM_EXT_LD_DONE);
  return EFI_SUCCESS;
}

/**
  M-PHY calibration words from the SID (DT: sid node, cells
  "ufs_cal_word_l"/"ufs_cal_word_h"). Missing or out-of-range values fall
  back to the PHY's automatic calibration.
**/
STATIC
VOID
ReadCalibration (
  OUT DW_UFS_MPHY_CONFIG  *Config
  )
{
  CONST CHAR8 *CONST  SidCompat[] = { "allwinner,sunxi-sid", NULL };
  INT32               Sid;
  INT32               Cell;
  UINT64              Base;
  UINT32              Offset;
  UINT32              Low;
  UINT32              High;
  UINT8               RateA;
  UINT8               RateB;

  Sid = FdtHelperFindCompatible (mUfs.Fdt, -1, SidCompat, NULL);
  if ((Sid < 0) || EFI_ERROR (FdtHelperGetReg (mUfs.Fdt, Sid, 0, &Base, NULL))) {
    DEBUG ((DEBUG_WARN, "%a: no SID node, PHY auto calibration\n", __func__));
    return;
  }

  Cell = FdtSubnodeOffset (mUfs.Fdt, Sid, "ufs_cal_word_l");
  if ((Cell < 0) || EFI_ERROR (FdtHelperGetU32 (mUfs.Fdt, Cell, "offset", &Offset))) {
    return;
  }

  Low  = MmioRead32 ((UINTN)Base + Offset);
  Cell = FdtSubnodeOffset (mUfs.Fdt, Sid, "ufs_cal_word_h");
  if ((Cell < 0) || EFI_ERROR (FdtHelperGetU32 (mUfs.Fdt, Cell, "offset", &Offset))) {
    return;
  }

  High = MmioRead32 ((UINTN)Base + Offset);
  DEBUG ((DEBUG_INFO, "%a: UFS cal words 0x%08x 0x%08x\n", __func__, Low, High));

  RateA = (UINT8)(High >> 16);
  RateB = (UINT8)(High >> 24);
  if ((RateA < 0x14) || (RateA > 0x4B)) {
    RateA = 0;
  }

  if ((RateB < 0x4B) || (RateB > 0x73)) {
    RateB = 0;
  }

  Config->CoarseTuneRateA   = RateA;
  Config->CoarseTuneRateB   = RateB;
  Config->HsRateA           = (RateB == 0) && (RateA != 0);
  Config->AttIdacOffset[0]  = (UINT8)(Low >> 16);
  Config->CtleIdacOffset[0] = (UINT8)(Low >> 24);
  Config->AttIdacOffset[1]  = (UINT8)High;
  Config->CtleIdacOffset[1] = (UINT8)(High >> 8);
  if ((Config->AttIdacOffset[0] == 0xFF) || (Config->CtleIdacOffset[0] == 0xFF) ||
      (Config->AttIdacOffset[1] == 0xFF) || (Config->CtleIdacOffset[1] == 0xFF))
  {
    ZeroMem (Config->AttIdacOffset, sizeof (Config->AttIdacOffset));
    ZeroMem (Config->CtleIdacOffset, sizeof (Config->CtleIdacOffset));
  }
}

STATIC
EFI_STATUS
EFIAPI
PlatformCallback (
  IN     EFI_HANDLE                            ControllerHandle,
  IN     EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE  CallbackPhase,
  IN OUT VOID                                  *CallbackData
  )
{
  DW_UFS_MPHY_CONFIG  Config;
  EFI_STATUS          Status;

  switch (CallbackPhase) {
    case EdkiiUfsHcPreLinkStartup:
      ZeroMem (&Config, sizeof (Config));
      Config.Lanes           = 2;
      Config.ReleasePhyReset = ReleasePhyReset;
      Config.SramExtLoadDone = SramExtLoadDone;
      ReadCalibration (&Config);
      mHsRateA = Config.HsRateA;
      return DwUfsMphyConfig (CallbackData, &Config);

    case EdkiiUfsHcPostLinkStartup:
      Status = DwUfsPostLinkStartup (CallbackData);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      //
      // edk2's UFS stack stays in PWM-G1; move to HS like the vendor driver
      // (host limit HS-G4). On failure the link stays usable in PWM.
      //
      Status = DwUfsChangePowerMode (CallbackData, UFS_MAX_HS_GEAR, mHsRateA);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "%a: staying in PWM-G1: %r\n", __func__, Status));
      }

      return EFI_SUCCESS;

    default:
      return EFI_SUCCESS;
  }
}

STATIC
EFI_STATUS
EFIAPI
OverrideHcInfo (
  IN     EFI_HANDLE         ControllerHandle,
  IN OUT EDKII_UFS_HC_INFO  *HcInfo
  )
{
  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL  mPlatform = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION,
  OverrideHcInfo,
  PlatformCallback,
  EdkiiUfsCardRefClkFreqObsolete,         // leave bRefClkFreq alone
  FALSE,
  FALSE
};

/**
  Clocks and resets, in the order of sunxi_ufs_sys_clk_init(); then the
  wrapper set-up of sunxi_ufs_host_top_init() up to releasing the core.
**/
STATIC
EFI_STATUS
HostInit (
  IN INT32  Node
  )
{
  EFI_STATUS  Status;
  UINT32      Value;

  // Start from everything held in reset.
  Reset ("phy_rst", TRUE);
  Reset ("controller_rst", TRUE);
  Clock ("axi_clk_gate", FALSE);
  Reset ("axi_rst", TRUE);
  Clock ("ahb_gate", FALSE);
  Reset ("ahb_rst", TRUE);

  Status = FdtDeviceSetClockRate (mUfs.Fdt, Node, "cfg_clk_gate", UFS_CFG_CLK_HZ);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: cfg clock rate: %r\n", __func__, Status));
    return Status;
  }

  Status = FdtDeviceSetClockRate (mUfs.Fdt, Node, "axi_clk_gate", UFS_AXI_CLK_HZ);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: axi clock rate: %r\n", __func__, Status));
    return Status;
  }

  if (EFI_ERROR (Clock ("cfg_clk_gate", TRUE)) ||
      EFI_ERROR (Reset ("ahb_rst", FALSE)) ||
      EFI_ERROR (Clock ("msi_lite", TRUE)) ||
      EFI_ERROR (Clock ("store_ahb", TRUE)) ||
      EFI_ERROR (Clock ("store_mbus", TRUE)) ||
      EFI_ERROR (Clock ("ahb_gate", TRUE)) ||
      EFI_ERROR (Reset ("axi_rst", FALSE)) ||
      EFI_ERROR (Clock ("axi_clk_gate", TRUE)) ||
      EFI_ERROR (Clock ("dcxo_ufs_gating", TRUE)) ||   // reference clock to the host
      EFI_ERROR (Clock ("dcxo_wakeup", TRUE)))         // reference clock out to the device
  {
    return EFI_DEVICE_ERROR;
  }

  //
  // Wrapper: SRAM mode, config clock 19.2 MHz, internal 26 MHz reference
  // (as the vendor driver forces), ref_clk_en_app from the wrapper.
  //
  MmioAnd32 (mUfs.Base + UFS_CFG, ~(UFS_CFG_SRAM_BYPASS | UFS_CFG_SRAM_EXT_LD_DONE));
  MmioAnd32 (mUfs.Base + UFS_CLK_GATE, ~(UFS_CLK_GATE_MPHY_CFGCLK | UFS_CLK_GATE_CLK24M));
  Value  = MmioRead32 (mUfs.Base + UFS_CFG);
  Value &= ~(UFS_CFG_CFG_CLK_MASK | UFS_CFG_REF_FREQ_MASK | UFS_CFG_REF_UNIPRO_SEL | UFS_CFG_REF_APP_SEL);
  Value |= UFS_CFG_CFG_CLK_19_2M | UFS_CFG_REF_FREQ_26M | UFS_CFG_REF_CLK_EN_APP;
  MmioWrite32 (mUfs.Base + UFS_CFG, Value);

  // Keep the UFS power domain on during hibernate (bus hangs otherwise).
  MmioAnd32 (mUfs.Base + UFS_PPU_ACTIVE, ~UFS_PPU_ACTIVE_EN);
  MmioOr32 (mUfs.Base + UFS_CLK_GATE, 0x800003FF);

  Status = Reset ("controller_rst", FALSE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Device reset: RST_n low >= 1 us, then give the device time.
  //
  MmioAnd32 (mUfs.Base + UFS_CFG, ~UFS_CFG_HW_RST_N);
  MicroSecondDelay (15);
  MmioOr32 (mUfs.Base + UFS_CFG, UFS_CFG_HW_RST_N);
  MicroSecondDelay (15000);

  DEBUG ((DEBUG_INFO, "%a: UFS_CFG 0x%08x CLK_GATE 0x%08x\n", __func__,
    MmioRead32 (mUfs.Base + UFS_CFG), MmioRead32 (mUfs.Base + UFS_CLK_GATE)));
  return EFI_SUCCESS;
}

STATIC
VOID
HostDisable (
  VOID
  )
{
  MmioWrite32 (mUfs.Base + UFS_HC_ENABLE_OFFSET, 0);
  MmioAnd32 (mUfs.Base + UFS_CFG, ~UFS_CFG_HW_RST_N);

  Reset ("phy_rst", TRUE);
  Reset ("controller_rst", TRUE);
  Reset ("axi_rst", TRUE);
  Reset ("ahb_rst", TRUE);

  Clock ("dcxo_ufs_gating", FALSE);
  Clock ("axi_clk_gate", FALSE);
  Clock ("ahb_gate", FALSE);
  Clock ("cfg_clk_gate", FALSE);
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VOID        *DevConfig;
  VOID        *NonDisc;
  EFI_STATUS  Status;

  gBS->CloseEvent (Event);

  if (!mUfs.Initialized) {
    return;
  }

  Status = gBS->LocateProtocol (&gEfiUfsDeviceConfigProtocolGuid, NULL, &DevConfig);
  if (!EFI_ERROR (Status)) {
    return;
  }

  if (mUfs.DeviceHandle != NULL) {
    gBS->DisconnectController (mUfs.DeviceHandle, NULL, NULL);
    Status = gBS->HandleProtocol (
                    mUfs.DeviceHandle,
                    &gEdkiiNonDiscoverableDeviceProtocolGuid,
                    &NonDisc
                    );
    if (!EFI_ERROR (Status) && (NonDisc != NULL)) {
      gBS->UninstallMultipleProtocolInterfaces (
             mUfs.DeviceHandle,
             &gEdkiiNonDiscoverableDeviceProtocolGuid,
             NonDisc,
             NULL
             );
    }

    mUfs.DeviceHandle = NULL;
  }

  if (mUfs.PlatformHandle != NULL) {
    gBS->UninstallMultipleProtocolInterfaces (
           mUfs.PlatformHandle,
           &gEdkiiUfsHcPlatformProtocolGuid,
           &mPlatform,
           NULL
           );
    mUfs.PlatformHandle = NULL;
  }

  HostDisable ();
  mUfs.Initialized = FALSE;
  DEBUG ((DEBUG_INFO, "%a: no UFS device detected; disabled %a\n", __func__, mUfs.Path));
}

STATIC
VOID
EFIAPI
UfsReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  UINT64                  Base;
  UINT64                  Size;
  CONST CHAR8 *CONST      Supplies[] = { "vcc", "vccq", "vccq2" };
  FDT_REGULATOR_PROTOCOL  *Regulator;
  UINTN                   Index;
  EFI_EVENT               ReadyToBoot;
  EFI_STATUS              Status;

  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, &Size))) {
    return;
  }

  mUfs.Fdt  = Fdt;
  mUfs.Base = (UINTN)Base;
  FdtGetPath ((VOID *)Fdt, Node, mUfs.Path, sizeof (mUfs.Path));

  for (Index = 0; Index < ARRAY_SIZE (Supplies); Index++) {
    if (!EFI_ERROR (FdtDeviceGetSupply (Fdt, Node, Supplies[Index], &Regulator))) {
      Status = Regulator->Enable (Regulator, TRUE);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "%a: %a-supply: %r\n", __func__, Supplies[Index], Status));
        return;
      }
    }
  }

  Status = HostInit (Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: host init failed: %r\n", __func__, Status));
    return;
  }

  mUfs.PlatformHandle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&mUfs.PlatformHandle, &gEdkiiUfsHcPlatformProtocolGuid, &mPlatform, NULL);
  if (EFI_ERROR (Status)) {
    HostDisable ();
    return;
  }

  mUfs.DeviceHandle = NULL;
  Status = RegisterNonDiscoverableMmioDevice (
             NonDiscoverableDeviceTypeUfs,
             NonDiscoverableDeviceDmaTypeNonCoherent,
             NULL,
             &mUfs.DeviceHandle,
             1,
             Base,
             Size
             );
  if (EFI_ERROR (Status)) {
    gBS->UninstallMultipleProtocolInterfaces (mUfs.PlatformHandle, &gEdkiiUfsHcPlatformProtocolGuid, &mPlatform, NULL);
    mUfs.PlatformHandle = NULL;
    HostDisable ();
    DEBUG ((DEBUG_ERROR, "%a: %a @ 0x%lx register failed: %r\n", __func__, mUfs.Path, Base, Status));
    return;
  }

  mUfs.Initialized = TRUE;
  (VOID)EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL, &ReadyToBoot);
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx registered: %r\n", __func__, mUfs.Path, Base, Status));
}

EFI_STATUS
EFIAPI
Sun60iUfsGlueDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Node;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  // edk2's UFS stack uses a single platform protocol: one controller.
  Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, NULL);
  if (Node < 0) {
    return EFI_NOT_FOUND;
  }

  return FdtDeviceWhenReady (Fdt, Node, UfsReady, NULL);
}
