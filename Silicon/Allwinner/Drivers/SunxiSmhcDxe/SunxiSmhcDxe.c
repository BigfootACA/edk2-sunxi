/** @file
  Allwinner SMHC: SD_MMC_HOST_PROTOCOL for SdMmcPassThruDxe. IDMAC for
  block transfers, PIO otherwise. SD up to SDR104 / DDR50, MMC HS / DDR52
  (HS200 / HS400 not offered: no eMMC to verify). Timing and phase tables
  follow the vendor BSP sunxi-mmc.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DmaLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/ResetNotification.h>
#include <Protocol/SdMmcHost.h>

#define SMHC_GCTRL    0x00
#define   GCTRL_SOFT_RESET   BIT0
#define   GCTRL_FIFO_RESET   BIT1
#define   GCTRL_DMA_RESET    BIT2
#define   GCTRL_DMA_ENABLE   BIT5
#define   GCTRL_DDR_MODE     BIT10
#define   GCTRL_ACCESS_AHB   BIT31
#define   GCTRL_RESETS       (GCTRL_SOFT_RESET | GCTRL_FIFO_RESET | GCTRL_DMA_RESET)
#define SMHC_CLKCR    0x04
#define   CLKCR_DIV_MASK     0xFF
#define   CLKCR_CARD_CLK_ON  BIT16
#define   CLKCR_LOW_POWER    BIT17
#define   CLKCR_MASK_DATA0   BIT31
#define SMHC_TMOUT    0x08
#define SMHC_WIDTH    0x0C
#define SMHC_BLKSZ    0x10
#define SMHC_BCNTR    0x14
#define SMHC_CMDR     0x18
#define   CMD_RESP_EXPECT    BIT6
#define   CMD_LONG_RESP      BIT7
#define   CMD_CHECK_CRC      BIT8
#define   CMD_DATA_EXPECT    BIT9
#define   CMD_WRITE          BIT10
#define   CMD_AUTO_STOP      BIT12
#define   CMD_WAIT_PRE_OVER  BIT13
#define   CMD_STOP_ABORT     BIT14
#define   CMD_SEND_INIT      BIT15
#define   CMD_UPCLK_ONLY     BIT21
#define   CMD_VOLTAGE_SWITCH BIT28
#define   CMD_START          BIT31
#define SMHC_CARG     0x1C
#define SMHC_RESP0    0x20
#define SMHC_IMASK    0x30
#define SMHC_RINT     0x38
#define   RINT_RESP_ERR      BIT1
#define   RINT_CMD_DONE      BIT2
#define   RINT_DATA_OVER     BIT3
#define   RINT_RESP_CRC      BIT6
#define   RINT_DATA_CRC      BIT7
#define   RINT_RESP_TIMEOUT  BIT8
#define   RINT_DATA_TIMEOUT  BIT9
#define   RINT_VOLTAGE_DONE  BIT10
#define   RINT_FIFO_ERR      BIT11
#define   RINT_HW_LOCKED     BIT12
#define   RINT_START_BIT     BIT13
#define   RINT_AUTO_CMD_DONE BIT14
#define   RINT_END_BIT       BIT15
#define   RINT_CMD_ERRORS    (RINT_RESP_ERR | RINT_RESP_CRC | RINT_RESP_TIMEOUT | RINT_HW_LOCKED)
#define   RINT_DATA_ERRORS   (RINT_DATA_CRC | RINT_DATA_TIMEOUT | RINT_FIFO_ERR | RINT_START_BIT | RINT_END_BIT)
#define SMHC_STATUS   0x3C
#define   STATUS_FIFO_EMPTY  BIT2
#define   STATUS_FIFO_FULL   BIT3
#define   STATUS_CARD_BUSY   BIT9
#define SMHC_FTRGL    0x40
#define SMHC_NTSR     0x5C
#define SMHC_DMAC     0x80
#define   DMAC_SOFT_RESET    BIT0
#define   DMAC_FIX_BURST     BIT1
#define   DMAC_IDMA_ON       BIT7
#define SMHC_DLBA     0x84
#define SMHC_IDST     0x88
#define   IDST_FATAL_BUS_ERR BIT2
#define   IDST_DES_INVALID   BIT4
#define   IDST_ABNORMAL_SUM  BIT9
#define   IDST_ALL           0x337
#define   IDST_ERRORS        (IDST_FATAL_BUS_ERR | IDST_DES_INVALID | IDST_ABNORMAL_SUM)
#define SMHC_IDIE     0x8C
#define   NTSR_2X_MODE       BIT31
#define   NTSR_CMD_PH_SHIFT  4
#define   NTSR_DAT_PH_SHIFT  8
#define   NTSR_PH_MASK       ((0x3U << NTSR_CMD_PH_SHIFT) | (0x3U << NTSR_DAT_PH_SHIFT))
#define SMHC_CSDC     0x54
#define   CSDC_CRC_DET_OTHER 3
#define SMHC_THLD     0x100
#define   THLD_CARD_RD_EN    BIT0
#define   THLD_CARD_RD_SHIFT 16
#define   THLD_CARD_RD_MASK  (0xFFFU << THLD_CARD_RD_SHIFT)
#define SMHC_DRV_DL   0x140
#define   DRV_CMD_PH_180     BIT16
#define   DRV_DAT_PH_180     BIT17
#define SMHC_DS_DL    0x148
#define SMHC_SAMP_DL  0x144
#define   SAMP_DL_SW_EN      BIT7
#define   SAMP_DL_MASK       0x3F
#define   SAMP_DL_STEPS      64
#define   SAMP_DL_MIN_WINDOW 12
#define SMHC_FIFO     0x200
#define SMHC_SMCV     0x300
#define   SMCV_VERSION_MASK  0xFFFFFF
#define   SMCV_V5P3          0x50300

//
// IDMAC descriptor, chain mode. From v5.3 the controller takes descriptor
// and buffer addresses in 4-byte units (BSP des_addr_shift): 16 GiB reach.
//
typedef struct {
  UINT32    Config;
  UINT32    Size;
  UINT32    Buffer;
  UINT32    Next;
} SMHC_IDMA_DESC;

#define DES_DIC        BIT1       // no interrupt on completion
#define DES_LAST       BIT2
#define DES_FIRST      BIT3
#define DES_CHAIN      BIT4
#define DES_OWN        BIT31      // set: owned by the IDMAC
#define DES_MAX_BYTES  4096       // per descriptor (BSP SUNXI_DES_SIZE_SDMMC_V5P3X)
#define DES_COUNT      8192       // 32 MiB: SdDxe's largest request is 0xFFFF blocks

#define CMD_TIMEOUT_US   100000
#define DATA_TIMEOUT_US  2000000
#define BUSY_TIMEOUT_US  2000000

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  UINT64                      Base;          // unaligned: device path nodes are packed
  EFI_DEVICE_PATH_PROTOCOL    End;
} SMHC_DEVICE_PATH;
#pragma pack()

#define SMHC_SIGNATURE  SIGNATURE_32 ('S', 'M', 'H', 'C')

typedef struct {
  UINT32                    Signature;
  SD_MMC_HOST_PROTOCOL      Host;
  SMHC_DEVICE_PATH          ControllerPath;
  UINTN                     Base;
  CONST VOID                *Fdt;
  CHAR8                     Path[96];
  BOOLEAN                   HaveCd;
  FDT_DEVICE_GPIO           Cd;
  FDT_REGULATOR_PROTOCOL    *Vmmc;
  BOOLEAN                   VmmcAlwaysOn;    // DT regulator-always-on: never switch it off
  BOOLEAN                   Io18;            // IO switched to 1.8 V
  BOOLEAN                   LowPower;        // DT sunxi-power-save-mode: gate the clock when idle
  UINT16                    LastCmdIndex;
  SD_MMC_HOST_TIMING        Timing;
  SMHC_IDMA_DESC            *Desc;           // NULL: PIO only
  EFI_PHYSICAL_ADDRESS      DescDevice;
  UINTN                     DmaShift;        // IDMAC address unit, log2 bytes
} SMHC;

#define SMHC_FROM_HOST(a)  CR (a, SMHC, Host, SMHC_SIGNATURE)

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,sunxi-mmc-v5p3x",
  "allwinner,sunxi-mmc-v4p6x",
  "allwinner,sunxi-mmc-v5p6x",
  NULL
};

//
// Tuning block patterns (SD Physical Layer 4.2.4.5, JESD84-B51 6.6.5.1).
//
STATIC CONST UINT8  mTuningBlock4Bit[64] = {
  0xff, 0x0f, 0xff, 0x00, 0xff, 0xcc, 0xc3, 0xcc, 0xc3, 0x3c, 0xcc, 0xff, 0xfe, 0xff, 0xfe, 0xef,
  0xff, 0xdf, 0xff, 0xdd, 0xff, 0xfb, 0xff, 0xfb, 0xbf, 0xff, 0x7f, 0xff, 0x77, 0xf7, 0xbd, 0xef,
  0xff, 0xf0, 0xff, 0xf0, 0x0f, 0xfc, 0xcc, 0x3c, 0xcc, 0x33, 0xcc, 0xcf, 0xff, 0xef, 0xff, 0xee,
  0xff, 0xfd, 0xff, 0xfd, 0xdf, 0xff, 0xbf, 0xff, 0xbb, 0xff, 0xf7, 0xff, 0xf7, 0x7f, 0x7b, 0xde,
};

STATIC
INT32
Node (
  IN SMHC  *Smhc
  )
{
  return FdtPathOffset (Smhc->Fdt, Smhc->Path);
}

STATIC
EFI_STATUS
WaitClear (
  IN SMHC    *Smhc,
  IN UINTN   Reg,
  IN UINT32  Mask,
  IN UINTN   TimeoutUs
  )
{
  while ((MmioRead32 (Smhc->Base + Reg) & Mask) != 0) {
    if (TimeoutUs-- == 0) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }

  return EFI_SUCCESS;
}

STATIC
VOID
ResetFifo (
  IN SMHC  *Smhc
  )
{
  MmioOr32 (Smhc->Base + SMHC_GCTRL, GCTRL_FIFO_RESET | GCTRL_DMA_RESET);
  WaitClear (Smhc, SMHC_GCTRL, GCTRL_FIFO_RESET | GCTRL_DMA_RESET, 10000);
}

/**
  Latch CLKCR into the card clock domain ("update clock" command). During
  the CMD11 sequence the command carries the voltage-switch flag, and RINT is
  left alone: the card can end the switch before this returns, and clearing
  COMMAND_DONE here would lose that.
**/
STATIC
EFI_STATUS
UpdateClock (
  IN SMHC     *Smhc,
  IN BOOLEAN  VoltageSwitch
  )
{
  EFI_STATUS  Status;

  MmioOr32 (Smhc->Base + SMHC_CLKCR, CLKCR_MASK_DATA0);
  MmioWrite32 (
    Smhc->Base + SMHC_CMDR,
    CMD_START | CMD_UPCLK_ONLY | CMD_WAIT_PRE_OVER | (VoltageSwitch ? CMD_VOLTAGE_SWITCH : 0)
    );
  Status = WaitClear (Smhc, SMHC_CMDR, CMD_START, 250000);
  if (!VoltageSwitch) {
    MmioWrite32 (Smhc->Base + SMHC_RINT, MmioRead32 (Smhc->Base + SMHC_RINT) & ~RINT_VOLTAGE_DONE);
  }

  MmioAnd32 (Smhc->Base + SMHC_CLKCR, ~CLKCR_MASK_DATA0);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: update clock timeout\n", __func__, Smhc->Path));
  }

  return Status;
}

STATIC
EFI_STATUS
CardClock (
  IN SMHC     *Smhc,
  IN BOOLEAN  On,
  IN BOOLEAN  VoltageSwitch
  )
{
  UINT32  Value;

  Value = MmioRead32 (Smhc->Base + SMHC_CLKCR) & ~(CLKCR_CARD_CLK_ON | CLKCR_LOW_POWER);
  if (On) {
    Value |= CLKCR_CARD_CLK_ON | ((Smhc->LowPower && !VoltageSwitch) ? CLKCR_LOW_POWER : 0);
  }

  MmioWrite32 (Smhc->Base + SMHC_CLKCR, Value);
  return UpdateClock (Smhc, VoltageSwitch);
}

/**
  Output (drive) phase 90 or 180 degrees, input (sample) phase 0..2, for
  CMD and DAT together; re-latched by toggling the 2x mode (BSP
  sunxi_mmc_set_dly_raw).
**/
STATIC
VOID
SetPhases (
  IN SMHC    *Smhc,
  IN UINT32  CmdDrv180,
  IN UINT32  DatDrv180,
  IN UINT32  SampleCmd,
  IN UINT32  SampleDat
  )
{
  UINT32  Value;

  Value  = MmioRead32 (Smhc->Base + SMHC_DRV_DL) & ~(DRV_CMD_PH_180 | DRV_DAT_PH_180);
  Value |= (CmdDrv180 != 0 ? DRV_CMD_PH_180 : 0) | (DatDrv180 != 0 ? DRV_DAT_PH_180 : 0);
  MmioWrite32 (Smhc->Base + SMHC_DRV_DL, Value);

  // 2x mode samples by phase: drop a delay-line sample point from tuning.
  MmioAnd32 (Smhc->Base + SMHC_SAMP_DL, ~SAMP_DL_SW_EN);
  Value  = MmioRead32 (Smhc->Base + SMHC_NTSR) & ~(NTSR_PH_MASK | NTSR_2X_MODE);
  Value |= (SampleCmd << NTSR_CMD_PH_SHIFT) | (SampleDat << NTSR_DAT_PH_SHIFT);
  MmioWrite32 (Smhc->Base + SMHC_NTSR, Value);
  MmioWrite32 (Smhc->Base + SMHC_NTSR, Value | NTSR_2X_MODE);
}

STATIC
BOOLEAN
IsDdr (
  IN SD_MMC_HOST_TIMING  Timing
  )
{
  return (Timing == SdMmcTimingDdr50) || (Timing == SdMmcTimingMmcDdr52);
}

//
// The OS gets one module rate in _DSD and can only change CLKCR. Keep
// that rate independent of the card UEFI happened to enumerate. A slot
// that started at HS must still allow SDR104 after a card change.
//
#define SD_UHS_MODULE_HZ  400000000U

STATIC
BOOLEAN
UseUhsModule (
  IN SMHC  *Smhc
  )
{
  if (Smhc->Host.Capability.NonRemovable &&
      (FdtGetProp (Smhc->Fdt, Node (Smhc), "mmc-hs200-1_8v", NULL) != NULL) &&
      (Smhc->Host.Capability.MaxClockHz >= SD_UHS_MODULE_HZ / 2))
  {
    return TRUE;
  }

  return !Smhc->Host.Capability.NonRemovable &&
         !Smhc->Host.Capability.NoSd &&
         Smhc->Host.Capability.Timing[SdMmcTimingSdr104] &&
         (Smhc->Host.Capability.MaxClockHz >= SD_UHS_MODULE_HZ / 2);
}

STATIC
EFI_STATUS
SetSdClock (
  IN  SMHC     *Smhc,
  IN  UINT32   ClockHz,
  IN  BOOLEAN  Ddr,
  OUT UINT64   *ModRate
  )
{
  EFI_STATUS  Status;
  UINT64      Target;
  UINT32      Divider;
  BOOLEAN     Fixed;

  // New timing divides the source by two, then by 2 * CLKCR.DIV
  // (bypassed at zero). DDR requires at least one divider stage.
  Fixed  = UseUhsModule (Smhc) && (ClockHz >= 400000);
  Target = (UINT64)ClockHz * (Ddr ? 4 : 2);
  if (Fixed) {
    Status = FdtDeviceSetClockRate (Smhc->Fdt, Node (Smhc), "mmc", SD_UHS_MODULE_HZ);
    Fixed  = !EFI_ERROR (Status);
  }

  if (!Fixed) {
    Status = FdtDeviceSetClockRate (Smhc->Fdt, Node (Smhc), "mmc", Target);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Status = FdtDeviceGetClockRate (Smhc->Fdt, Node (Smhc), "mmc", ModRate);
  if (EFI_ERROR (Status) || (*ModRate == 0)) {
    return EFI_DEVICE_ERROR;
  }

  Divider = Ddr ? 1 : 0;
  if (Fixed && (*ModRate > Target)) {
    Divider = (UINT32)((*ModRate - 1) / (4ULL * ClockHz) + 1);
    if (Divider > CLKCR_DIV_MASK) {
      return EFI_UNSUPPORTED;
    }
  }

  MmioAndThenOr32 (Smhc->Base + SMHC_CLKCR, ~CLKCR_DIV_MASK, Divider);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SmhcSetBus (
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN UINT32                ClockHz,
  IN UINT8                 BusWidth,
  IN SD_MMC_HOST_TIMING    Timing
  )
{
  SMHC        *Smhc;
  EFI_STATUS  Status;
  UINT64      ModRate;
  BOOLEAN     Ddr;

  Smhc = SMHC_FROM_HOST (This);
  if ((Timing == SdMmcTimingMmcHs200) || (Timing == SdMmcTimingMmcHs400)) {
    return EFI_UNSUPPORTED;
  }

  switch (BusWidth) {
    case 1:
      MmioWrite32 (Smhc->Base + SMHC_WIDTH, 0);
      break;
    case 4:
      MmioWrite32 (Smhc->Base + SMHC_WIDTH, 1);
      break;
    case 8:
      MmioWrite32 (Smhc->Base + SMHC_WIDTH, 2);
      break;
    default:
      return EFI_UNSUPPORTED;
  }

  // Card clock off while the source and the mode change.
  Status = CardClock (Smhc, FALSE, FALSE);
  if (EFI_ERROR (Status) || (ClockHz == 0)) {
    return Status;
  }

  Ddr    = IsDdr (Timing);
  Status = SetSdClock (Smhc, ClockHz, Ddr, &ModRate);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: module clock for %u Hz: %r\n", __func__, Smhc->Path, ClockHz, Status));
    return Status;
  }

  MmioWrite32 (
    Smhc->Base + SMHC_GCTRL,
    (MmioRead32 (Smhc->Base + SMHC_GCTRL) & ~(GCTRL_DDR_MODE | GCTRL_RESETS)) | (Ddr ? GCTRL_DDR_MODE : 0)
    );

  //
  // Default phases per clock band (BSP sunxi_mmc_init_priv_v5p3x): up to
  // 26 MHz and above 52 MHz CMD out 180 / DAT out 90 / sample 0; 52 MHz
  // bands (SDR and DDR) all 180 / sample 1. Tuning may change them later.
  //
  if ((ClockHz > 26000000) && (ClockHz <= 52000000)) {
    SetPhases (Smhc, 1, 1, 1, 1);
  } else {
    SetPhases (Smhc, 1, 0, 0, 0);
  }

  Smhc->Timing = Timing;
  Status       = CardClock (Smhc, TRUE, FALSE);
  DEBUG ((DEBUG_INFO, "%a: %a: %u Hz (module %lu Hz), %u-bit, timing %u\n", __func__, Smhc->Path,
    ClockHz, ModRate, BusWidth, Timing));
  return Status;
}

/**
  Card power off, IO back to 3.3 V (pinctrl "default"), power on. A supply
  the DT marks always-on also feeds other parts of the board (VCC-IO on the
  A733 boards) and stays on; then only the IO goes back to 3.3 V.
**/
STATIC
EFI_STATUS
PowerCycleCard (
  IN SMHC  *Smhc
  )
{
  EFI_STATUS  Status;
  BOOLEAN     ReleasePins;

  ReleasePins = (Smhc->Vmmc != NULL) && !Smhc->VmmcAlwaysOn &&
                (FdtDeviceStringIndex (Smhc->Fdt, Node (Smhc), "pinctrl-names", "power-off") >= 0);
  if (ReleasePins) {
    // A warm reset can leave the card powered through CMD/DAT pull-ups.
    Status = CardClock (Smhc, FALSE, FALSE);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = FdtDeviceSetPinctrlState (Smhc->Fdt, Node (Smhc), "power-off");
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  if ((Smhc->Vmmc != NULL) && !Smhc->VmmcAlwaysOn) {
    Status = Smhc->Vmmc->Enable (Smhc->Vmmc, FALSE);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "%a: %a: VMMC off: %r\n", __func__, Smhc->Path, Status));
    }

    MicroSecondDelay (50 * 1000);          // let VDD fall below 0.5 V (SD 6.4.1.2)
    Status = Smhc->Vmmc->Enable (Smhc->Vmmc, TRUE);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "%a: %a: VMMC on: %r\n", __func__, Smhc->Path, Status));
      return Status;
    }

    MicroSecondDelay (10 * 1000);          // ramp-up and power-up time
  }

  //
  // IO back to 3.3 V only with power on: on boards like the Cubie A7Z the
  // 3.3 V IO input of the PF switch (vqmmc33sw) is the card supply itself.
  //
  if (ReleasePins || Smhc->Io18) {
    Status = FdtDeviceSetPinctrlState (Smhc->Fdt, Node (Smhc), "default");
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Smhc->Io18 = FALSE;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SmhcReset (
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN BOOLEAN               PowerCycle
  )
{
  SMHC        *Smhc;
  EFI_STATUS  Status;

  Smhc = SMHC_FROM_HOST (This);
  if (PowerCycle) {
    Status = PowerCycleCard (Smhc);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  MmioWrite32 (Smhc->Base + SMHC_GCTRL, GCTRL_RESETS);
  Status = WaitClear (Smhc, SMHC_GCTRL, GCTRL_RESETS, 10000);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: controller reset timeout\n", __func__, Smhc->Path));
    return Status;
  }

  MmioWrite32 (Smhc->Base + SMHC_TMOUT, 0xFFFFFF40);    // data timeout max, response 0x40
  MmioWrite32 (Smhc->Base + SMHC_FTRGL, 0x20070008);    // RX 7 / TX 8 words, burst 8
  MmioWrite32 (Smhc->Base + SMHC_DMAC, DMAC_SOFT_RESET);
  WaitClear (Smhc, SMHC_DMAC, DMAC_SOFT_RESET, 10000);
  MmioWrite32 (Smhc->Base + SMHC_IDIE, 0);
  MmioWrite32 (Smhc->Base + SMHC_IDST, IDST_ALL);
  MmioWrite32 (Smhc->Base + SMHC_IMASK, 0);             // polled
  MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
  MmioWrite32 (Smhc->Base + SMHC_GCTRL, GCTRL_ACCESS_AHB);
  Smhc->LastCmdIndex = 0xFFFF;
  return SmhcSetBus (This, 400000, 1, SdMmcTimingLegacy);
}

STATIC
EFI_STATUS
EFIAPI
SmhcCardPresent (
  IN  SD_MMC_HOST_PROTOCOL  *This,
  OUT BOOLEAN               *Present
  )
{
  SMHC     *Smhc;
  BOOLEAN  Value;

  Smhc     = SMHC_FROM_HOST (This);
  *Present = TRUE;
  if (This->Capability.NonRemovable || !Smhc->HaveCd) {
    return EFI_SUCCESS;
  }

  if (!EFI_ERROR (Smhc->Cd.Provider->Get (Smhc->Cd.Provider, Smhc->Cd.Cells, Smhc->Cd.CellCount, &Value))) {
    *Present = Value;                     // logical level, polarity per the cd-gpios flags
  }

  return EFI_SUCCESS;
}

/**
  Recover from a failed command: the command state machine is not idle yet
  and a late "command done" would complete the next command without it
  being sent (seen as CMD5 succeeding 10 us after a CMD1 timeout). Soft
  reset keeps the configuration registers (u-boot sunxi_mmc does the same).
**/
STATIC
VOID
Recover (
  IN SMHC  *Smhc
  )
{
  UINT32  DrvDl;
  UINT32  SampDl;
  UINT32  DsDl;
  UINT32  Ntsr;

  //
  // The reset loses the timing registers (BSP sunxi_mmc_save/restore_spec_reg
  // around every host reset).
  //
  DrvDl  = MmioRead32 (Smhc->Base + SMHC_DRV_DL);
  SampDl = MmioRead32 (Smhc->Base + SMHC_SAMP_DL);
  DsDl   = MmioRead32 (Smhc->Base + SMHC_DS_DL);
  Ntsr   = MmioRead32 (Smhc->Base + SMHC_NTSR);
  MmioOr32 (Smhc->Base + SMHC_GCTRL, GCTRL_RESETS);
  WaitClear (Smhc, SMHC_GCTRL, GCTRL_RESETS, 10000);
  MmioWrite32 (Smhc->Base + SMHC_DRV_DL, DrvDl);
  MmioWrite32 (Smhc->Base + SMHC_SAMP_DL, SampDl);
  MmioWrite32 (Smhc->Base + SMHC_DS_DL, DsDl);
  MmioWrite32 (Smhc->Base + SMHC_NTSR, Ntsr);
  UpdateClock (Smhc, FALSE);
  MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
}

STATIC
EFI_STATUS
WaitRint (
  IN  SMHC    *Smhc,
  IN  UINT32  Done,
  IN  UINT32  Errors,
  IN  UINTN   TimeoutUs,
  OUT UINT32  *Rint
  )
{
  UINTN  Us;

  for (Us = 0; ; Us++) {
    *Rint = MmioRead32 (Smhc->Base + SMHC_RINT);
    if ((*Rint & Errors) != 0) {
      return ((*Rint & (RINT_RESP_TIMEOUT | RINT_DATA_TIMEOUT)) != 0) ? EFI_TIMEOUT : EFI_DEVICE_ERROR;
    }

    if ((*Rint & Done) == Done) {
      return EFI_SUCCESS;
    }

    if (Us >= TimeoutUs) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }
}

/**
  Map the buffer and arm the IDMAC with a descriptor chain over it. Before
  the command goes out (BSP sunxi_mmc_start_dma).

  @retval EFI_UNSUPPORTED  Not a DMA candidate: use PIO.
**/
STATIC
EFI_STATUS
DmaStart (
  IN  SMHC     *Smhc,
  IN  VOID     *Buffer,
  IN  UINT32   Length,
  IN  BOOLEAN  Write,
  OUT VOID     **Mapping
  )
{
  EFI_PHYSICAL_ADDRESS  Device;
  UINTN                 Mapped;
  UINTN                 Count;
  UINTN                 Index;
  EFI_STATUS            Status;

  if ((Smhc->Desc == NULL) || (Length > DES_COUNT * DES_MAX_BYTES)) {
    return EFI_UNSUPPORTED;
  }

  Mapped = Length;
  Status = DmaMap (Write ? MapOperationBusMasterRead : MapOperationBusMasterWrite, Buffer, &Mapped, &Device, Mapping);
  if (EFI_ERROR (Status)) {
    return EFI_UNSUPPORTED;
  }

  if ((Mapped < Length) || ((Device & 3) != 0) || (RShiftU64 (Device + Length - 1, Smhc->DmaShift) > MAX_UINT32)) {
    DmaUnmap (*Mapping);
    return EFI_UNSUPPORTED;
  }

  Count = (Length + DES_MAX_BYTES - 1) / DES_MAX_BYTES;
  for (Index = 0; Index < Count; Index++) {
    Smhc->Desc[Index].Config = DES_CHAIN | DES_OWN | DES_DIC;
    Smhc->Desc[Index].Size   = MIN (Length - (UINT32)(Index * DES_MAX_BYTES), DES_MAX_BYTES);
    Smhc->Desc[Index].Buffer = (UINT32)RShiftU64 (Device + Index * DES_MAX_BYTES, Smhc->DmaShift);
    Smhc->Desc[Index].Next   = (UINT32)RShiftU64 (Smhc->DescDevice + (Index + 1) * sizeof (SMHC_IDMA_DESC), Smhc->DmaShift);
  }

  Smhc->Desc[0].Config         |= DES_FIRST;
  Smhc->Desc[Count - 1].Config  = (Smhc->Desc[Count - 1].Config | DES_LAST) & ~DES_DIC;
  Smhc->Desc[Count - 1].Next    = 0;
  MemoryFence ();                         // descriptors (uncached) before the IDMAC starts

  MmioWrite32 (Smhc->Base + SMHC_DMAC, DMAC_SOFT_RESET);
  WaitClear (Smhc, SMHC_DMAC, DMAC_SOFT_RESET, 10000);
  MmioWrite32 (Smhc->Base + SMHC_IDST, IDST_ALL);
  MmioWrite32 (Smhc->Base + SMHC_IDIE, 0);
  MmioWrite32 (
    Smhc->Base + SMHC_GCTRL,
    (MmioRead32 (Smhc->Base + SMHC_GCTRL) & ~(GCTRL_ACCESS_AHB | GCTRL_RESETS)) | GCTRL_DMA_ENABLE
    );
  MmioWrite32 (Smhc->Base + SMHC_DLBA, (UINT32)RShiftU64 (Smhc->DescDevice, Smhc->DmaShift));
  MmioWrite32 (Smhc->Base + SMHC_DMAC, DMAC_FIX_BURST | DMAC_IDMA_ON);
  return EFI_SUCCESS;
}

/**
  Stop the IDMAC, hand the FIFO back to the CPU and unmap (BSP
  sunxi_mmc_finalize_request).
**/
STATIC
VOID
DmaStop (
  IN SMHC  *Smhc,
  IN VOID  *Mapping
  )
{
  MmioWrite32 (Smhc->Base + SMHC_IDST, IDST_ALL);
  MmioWrite32 (Smhc->Base + SMHC_DMAC, DMAC_SOFT_RESET);
  WaitClear (Smhc, SMHC_DMAC, DMAC_SOFT_RESET, 10000);
  MmioOr32 (Smhc->Base + SMHC_GCTRL, GCTRL_DMA_RESET | GCTRL_FIFO_RESET);
  WaitClear (Smhc, SMHC_GCTRL, GCTRL_DMA_RESET | GCTRL_FIFO_RESET, 10000);
  MmioWrite32 (
    Smhc->Base + SMHC_GCTRL,
    (MmioRead32 (Smhc->Base + SMHC_GCTRL) & ~(GCTRL_DMA_ENABLE | GCTRL_RESETS)) | GCTRL_ACCESS_AHB
    );
  DmaUnmap (Mapping);
}

/**
  Wait for the end of a DMA data phase: DATA_OVER (and the automatic CMD12),
  then the IDMAC releasing the last descriptor.
**/
STATIC
EFI_STATUS
DmaWait (
  IN  SMHC     *Smhc,
  IN  UINT32   Length,
  IN  BOOLEAN  AutoStop,
  OUT UINT32   *Rint
  )
{
  UINT32  Done;
  UINT32  Idst;
  UINTN   Us;
  UINTN   TimeoutUs;
  UINTN   Last;

  Done      = RINT_DATA_OVER | (AutoStop ? RINT_AUTO_CMD_DONE : 0);
  TimeoutUs = DATA_TIMEOUT_US + Length / 4;   // no slower than 4 MB/s
  for (Us = 0; ; Us++) {
    *Rint = MmioRead32 (Smhc->Base + SMHC_RINT);
    Idst  = MmioRead32 (Smhc->Base + SMHC_IDST);
    if ((*Rint & RINT_DATA_ERRORS) != 0) {
      return ((*Rint & RINT_DATA_TIMEOUT) != 0) ? EFI_TIMEOUT : EFI_DEVICE_ERROR;
    }

    if ((Idst & IDST_ERRORS) != 0) {
      DEBUG ((DEBUG_ERROR, "%a: %a: IDMAC error, IDST 0x%x\n", __func__, Smhc->Path, Idst));
      return EFI_DEVICE_ERROR;
    }

    if ((*Rint & Done) == Done) {
      break;
    }

    if (Us >= TimeoutUs) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }

  Last = (Length - 1) / DES_MAX_BYTES;
  for (Us = 0; (*(volatile UINT32 *)&Smhc->Desc[Last].Config & DES_OWN) != 0; Us++) {
    if (Us >= 10000) {
      DEBUG ((DEBUG_ERROR, "%a: %a: descriptor %u still owned by the IDMAC\n", __func__, Smhc->Path, Last));
      return EFI_DEVICE_ERROR;
    }

    MicroSecondDelay (1);
  }

  return EFI_SUCCESS;
}

/**
  End a multi-block transfer that failed: the automatic CMD12 is not sent
  then, and the card stays in the data or receive state, where it takes no
  other transfer command. After Recover().

  A card that did return to the transfer state does not answer (CMD12 is
  illegal there); that is fine.
**/
STATIC
VOID
StopTransfer (
  IN SMHC  *Smhc
  )
{
  EFI_STATUS  Status;
  UINT32      Rint;

  Status = WaitClear (Smhc, SMHC_CMDR, CMD_START, CMD_TIMEOUT_US);
  if (!EFI_ERROR (Status)) {
    MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
    MmioWrite32 (Smhc->Base + SMHC_CARG, 0);
    MmioWrite32 (Smhc->Base + SMHC_CMDR, CMD_START | CMD_STOP_ABORT | CMD_RESP_EXPECT | CMD_CHECK_CRC | 12);
    Smhc->LastCmdIndex = 12;
    Status             = WaitRint (Smhc, RINT_CMD_DONE, RINT_CMD_ERRORS, CMD_TIMEOUT_US, &Rint);
  }

  if (!EFI_ERROR (Status)) {
    Status = WaitClear (Smhc, SMHC_STATUS, STATUS_CARD_BUSY, BUSY_TIMEOUT_US);
  }

  DEBUG ((DEBUG_INFO, "%a: %a: CMD12: %r\n", __func__, Smhc->Path, Status));
  if (EFI_ERROR (Status)) {
    Recover (Smhc);
  } else {
    MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
  }
}

/**
  One command, with its data phase through the IDMAC or PIO'd through the
  FIFO.
**/
STATIC
EFI_STATUS
Execute (
  IN     SMHC                                 *Smhc,
  IN OUT EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  *Packet,
  IN     UINT32                               ExtraFlags
  )
{
  EFI_SD_MMC_COMMAND_BLOCK  *Cmd;
  UINT32                    CmdReg;
  UINT32                    Rint;
  UINT32                    *Buffer;
  UINT32                    Length;
  UINTN                     Words;
  UINTN                     Us;
  BOOLEAN                   Write;
  BOOLEAN                   AutoStop;
  UINT32                    R2[4];
  EFI_STATUS                Status;
  VOID                      *Mapping;

  Mapping = NULL;
  Rint    = 0;
  Cmd     = Packet->SdMmcCmdBlk;
  Write  = Packet->OutTransferLength != 0;
  Length = Write ? Packet->OutTransferLength : Packet->InTransferLength;
  Buffer = Write ? Packet->OutDataBuffer : Packet->InDataBuffer;
  if ((Length != 0) && ((Buffer == NULL) || ((Length % 4) != 0) || ((Length > 512) && ((Length % 512) != 0)))) {
    return EFI_INVALID_PARAMETER;
  }

  CmdReg = CMD_START | CMD_WAIT_PRE_OVER | (Cmd->CommandIndex & 0x3F) | ExtraFlags;
  if (Cmd->CommandType != SdMmcCommandTypeBc) {
    CmdReg |= CMD_RESP_EXPECT;
    if (Cmd->ResponseType == SdMmcResponseTypeR2) {
      CmdReg |= CMD_LONG_RESP;
    }

    if ((Cmd->ResponseType != SdMmcResponseTypeR3) && (Cmd->ResponseType != SdMmcResponseTypeR4)) {
      CmdReg |= CMD_CHECK_CRC;
    }
  }

  if (Cmd->CommandIndex == 0) {
    CmdReg |= CMD_SEND_INIT;
  } else if (Cmd->CommandIndex == 12) {
    CmdReg = (CmdReg | CMD_STOP_ABORT) & ~CMD_WAIT_PRE_OVER;
  }

  //
  // Open-ended multi-block transfers (not preceded by CMD23) end with an
  // automatic CMD12, as SdDxe expects of the host.
  //
  AutoStop = (Length > 512) && ((Cmd->CommandIndex == 18) || (Cmd->CommandIndex == 25)) && (Smhc->LastCmdIndex != 23);
  if (Length != 0) {
    CmdReg |= CMD_DATA_EXPECT | (Write ? CMD_WRITE : 0) | (AutoStop ? CMD_AUTO_STOP : 0);
    ResetFifo (Smhc);
    MmioWrite32 (Smhc->Base + SMHC_BLKSZ, (Length < 512) ? Length : 512);
    MmioWrite32 (Smhc->Base + SMHC_BCNTR, Length);

    //
    // SDR50/SDR104 reads: start a block only when the FIFO can take all of
    // it, the card cannot be paused mid-block (BSP thld_ctl_for_sdmmc_v5p3x).
    //
    if (!Write && ((Smhc->Timing == SdMmcTimingSdr50) || (Smhc->Timing == SdMmcTimingSdr104))) {
      MmioWrite32 (
        Smhc->Base + SMHC_THLD,
        (MmioRead32 (Smhc->Base + SMHC_THLD) & ~THLD_CARD_RD_MASK) |
        (((Length < 512) ? Length : 512) << THLD_CARD_RD_SHIFT) | THLD_CARD_RD_EN
        );
    } else {
      MmioAnd32 (Smhc->Base + SMHC_THLD, ~THLD_CARD_RD_EN);
    }

    // Whole blocks through the IDMAC; tuning blocks and register reads PIO.
    if (((Length % 512) == 0) && EFI_ERROR (DmaStart (Smhc, Buffer, Length, Write, &Mapping))) {
      Mapping = NULL;
    }
  }

  // The controller ignores a CMDR write while the previous one is pending.
  if (EFI_ERROR (WaitClear (Smhc, SMHC_CMDR, CMD_START, CMD_TIMEOUT_US))) {
    DEBUG ((DEBUG_ERROR, "%a: %a: controller busy before CMD%u\n", __func__, Smhc->Path, Cmd->CommandIndex));
    Status = EFI_DEVICE_ERROR;
    goto Fail;
  }

  MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
  MmioWrite32 (Smhc->Base + SMHC_CARG, Cmd->CommandArgument);
  MmioWrite32 (Smhc->Base + SMHC_CMDR, CmdReg);
  Smhc->LastCmdIndex = Cmd->CommandIndex;

  //
  // CMD11 (voltage-switch flag): the controller flags the response with
  // VOLTAGE_CHANGE_DONE; COMMAND_DONE follows only once the switch sequence
  // ends (BSP: SDXC_SWITCH_DDONE_BIT).
  //
  Status = WaitRint (
             Smhc,
             ((ExtraFlags & CMD_VOLTAGE_SWITCH) != 0) ? RINT_VOLTAGE_DONE : RINT_CMD_DONE,
             RINT_CMD_ERRORS,
             CMD_TIMEOUT_US,
             &Rint
             );
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  if (Packet->SdMmcStatusBlk != NULL) {
    if (Cmd->ResponseType == SdMmcResponseTypeR2) {
      //
      // RESP0..3 hold all 128 bits (CRC7 in [7:1]); the pass-thru layout is
      // SDHCI's: response bits [127:8] (SdDxe/EmmcDxe copy CID/CSD from it).
      //
      R2[0] = MmioRead32 (Smhc->Base + SMHC_RESP0 + 0);
      R2[1] = MmioRead32 (Smhc->Base + SMHC_RESP0 + 4);
      R2[2] = MmioRead32 (Smhc->Base + SMHC_RESP0 + 8);
      R2[3] = MmioRead32 (Smhc->Base + SMHC_RESP0 + 12);
      Packet->SdMmcStatusBlk->Resp0 = (R2[0] >> 8) | (R2[1] << 24);
      Packet->SdMmcStatusBlk->Resp1 = (R2[1] >> 8) | (R2[2] << 24);
      Packet->SdMmcStatusBlk->Resp2 = (R2[2] >> 8) | (R2[3] << 24);
      Packet->SdMmcStatusBlk->Resp3 = R2[3] >> 8;
    } else {
      Packet->SdMmcStatusBlk->Resp0 = MmioRead32 (Smhc->Base + SMHC_RESP0);
    }
  }

  if (Mapping != NULL) {
    Status = DmaWait (Smhc, Length, AutoStop, &Rint);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }

    DmaStop (Smhc, Mapping);
    Mapping = NULL;
  } else if (Length != 0) {
    for (Words = Length / 4, Us = 0; Words > 0; ) {
      Rint = MmioRead32 (Smhc->Base + SMHC_RINT);
      if ((Rint & RINT_DATA_ERRORS) != 0) {
        Status = ((Rint & RINT_DATA_TIMEOUT) != 0) ? EFI_TIMEOUT : EFI_DEVICE_ERROR;
        goto Fail;
      }

      if (Write) {
        if ((MmioRead32 (Smhc->Base + SMHC_STATUS) & STATUS_FIFO_FULL) == 0) {
          MmioWrite32 (Smhc->Base + SMHC_FIFO, *Buffer++);
          Words--;
          Us = 0;
          continue;
        }
      } else if ((MmioRead32 (Smhc->Base + SMHC_STATUS) & STATUS_FIFO_EMPTY) == 0) {
        *Buffer++ = MmioRead32 (Smhc->Base + SMHC_FIFO);
        Words--;
        Us = 0;
        continue;
      }

      if (Us++ >= DATA_TIMEOUT_US) {
        Status = EFI_TIMEOUT;
        goto Fail;
      }

      MicroSecondDelay (1);
    }

    Status = WaitRint (
               Smhc,
               RINT_DATA_OVER | (AutoStop ? RINT_AUTO_CMD_DONE : 0),
               RINT_DATA_ERRORS,
               DATA_TIMEOUT_US,
               &Rint
               );
    if (EFI_ERROR (Status)) {
      goto Fail;
    }
  }

  // R1b and writes: wait for the card to release DAT0.
  if ((Cmd->ResponseType == SdMmcResponseTypeR1b) || Write) {
    Status = WaitClear (Smhc, SMHC_STATUS, STATUS_CARD_BUSY, BUSY_TIMEOUT_US);
  }

  MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
  return Status;

Fail:
  //
  // Card-type probing (CMD1 for MMC, CMD5 for SDIO, CMD8 for SD v1, CMD55
  // on an MMC) times out on purpose; keep that quiet.
  //
  // CMD7 with RCA 0 deselects: no card answers it. Tuning fails on purpose.
  // Bus mode changes (CMD6, CMD11) can fail at a speed the board does not
  // carry; the bring-up falls back and reports it.
  //
  if (!(((Status == EFI_TIMEOUT) && ((Cmd->CommandIndex == 1) || (Cmd->CommandIndex == 5) ||
                                     (Cmd->CommandIndex == 8) || (Cmd->CommandIndex == 55) ||
                                     ((Cmd->CommandIndex == 7) && (Cmd->CommandArgument == 0)))) ||
        (Cmd->CommandIndex == 19) || (Cmd->CommandIndex == 21)))
  {
    DEBUG ((
      ((Cmd->CommandIndex == 6) || (Cmd->CommandIndex == 11)) ? DEBUG_INFO : DEBUG_ERROR,
      "%a: %a: CMD%u arg 0x%x len %u: %r (RINT 0x%x)\n",
      __func__,
      Smhc->Path,
      Cmd->CommandIndex,
      Cmd->CommandArgument,
      Length,
      Status,
      Rint
      ));
  }

  if (Mapping != NULL) {
    DmaStop (Smhc, Mapping);
  }

  Recover (Smhc);
  if ((Cmd->CommandIndex == 18) || (Cmd->CommandIndex == 25)) {
    StopTransfer (Smhc);
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
SmhcCommand (
  IN     SD_MMC_HOST_PROTOCOL                 *This,
  IN OUT EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  *Packet
  )
{
  if ((Packet == NULL) || (Packet->SdMmcCmdBlk == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  return Execute (SMHC_FROM_HOST (This), Packet, 0);
}

/**
  CMD11 and the switch to 1.8 V IO (SD 4.2.4.2; BSP: CMD11 and the clock
  updates around it carry the voltage-switch flag, the controller reports
  the end of the sequence with RINT VOLTAGE_CHANGE_DONE).

  @param[in] CardAt18  The card already signals at 1.8 V: switch the IO only.
**/
STATIC
EFI_STATUS
EFIAPI
SmhcSwitchSignalVoltage (
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN BOOLEAN               CardAt18
  )
{
  SMHC                                 *Smhc;
  EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  Packet;
  EFI_SD_MMC_COMMAND_BLOCK             Cmd;
  EFI_SD_MMC_STATUS_BLOCK              Resp;
  EFI_STATUS                           Status;
  UINT32                               Rint;

  Smhc = SMHC_FROM_HOST (This);
  if (!This->Capability.Signal18) {
    return EFI_UNSUPPORTED;
  }

  if (CardAt18) {
    Status = CardClock (Smhc, FALSE, FALSE);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = FdtDeviceSetPinctrlState (Smhc->Fdt, Node (Smhc), "mmc_1v8");
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "%a: %a: IO to 1.8 V: %r\n", __func__, Smhc->Path, Status));
      return Status;
    }

    Smhc->Io18 = TRUE;
    MicroSecondDelay (10 * 1000);
    return CardClock (Smhc, TRUE, FALSE);
  }

  // Clock running without low-power gating during the switch.
  Status = CardClock (Smhc, TRUE, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (&Packet, sizeof (Packet));
  ZeroMem (&Cmd, sizeof (Cmd));
  Cmd.CommandIndex      = 11;
  Cmd.CommandType       = SdMmcCommandTypeAc;
  Cmd.ResponseType      = SdMmcResponseTypeR1;
  Packet.SdMmcCmdBlk    = &Cmd;
  Packet.SdMmcStatusBlk = &Resp;
  Status                = Execute (Smhc, &Packet, CMD_VOLTAGE_SWITCH);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // The card now drives CMD and DAT[3:0] low; stop the clock, switch the IO.
  Status = CardClock (Smhc, FALSE, TRUE);
  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceSetPinctrlState (Smhc->Fdt, Node (Smhc), "mmc_1v8");
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: IO to 1.8 V: %r\n", __func__, Smhc->Path, Status));
    return Status;
  }

  Smhc->Io18 = TRUE;
  MicroSecondDelay (10 * 1000);             // >= 5 ms with the clock stopped

  MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
  Status = CardClock (Smhc, TRUE, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // The card releases DAT[3:0] within 1 ms of the clock restarting; the
  // controller then ends the sequence with COMMAND_DONE.
  //
  Status = WaitRint (Smhc, RINT_CMD_DONE, 0, 10 * 1000, &Rint);
  MmioWrite32 (Smhc->Base + SMHC_RINT, 0xFFFFFFFF);
  if (EFI_ERROR (Status) || ((MmioRead32 (Smhc->Base + SMHC_STATUS) & STATUS_CARD_BUSY) != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: card did not complete the switch (RINT 0x%x, STATUS 0x%x)\n",
      __func__, Smhc->Path, Rint, MmioRead32 (Smhc->Base + SMHC_STATUS)));
    return EFI_DEVICE_ERROR;
  }

  // Back to normal clock gating.
  Status = CardClock (Smhc, TRUE, FALSE);
  DEBUG ((DEBUG_INFO, "%a: %a: IO at 1.8 V\n", __func__, Smhc->Path));
  return Status;
}

/**
  Read the tuning block a few times; TRUE if every read is clean.
**/
STATIC
BOOLEAN
TuningPass (
  IN SMHC    *Smhc,
  IN UINT16  TuningCommand
  )
{
  EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  Packet;
  EFI_SD_MMC_COMMAND_BLOCK             Cmd;
  EFI_SD_MMC_STATUS_BLOCK              Resp;
  UINT32                               Block[32];
  UINT32                               Length;
  UINTN                                Try;

  Length = (MmioRead32 (Smhc->Base + SMHC_WIDTH) == 2) ? 128 : 64;
  for (Try = 0; Try < 2; Try++) {
    ZeroMem (&Packet, sizeof (Packet));
    ZeroMem (&Cmd, sizeof (Cmd));
    ZeroMem (Block, sizeof (Block));
    Cmd.CommandIndex        = TuningCommand;
    Cmd.CommandType         = SdMmcCommandTypeAdtc;
    Cmd.ResponseType        = SdMmcResponseTypeR1;
    Packet.SdMmcCmdBlk      = &Cmd;
    Packet.SdMmcStatusBlk   = &Resp;
    Packet.InDataBuffer     = Block;
    Packet.InTransferLength = Length;
    if (EFI_ERROR (Execute (Smhc, &Packet, 0))) {
      //
      // The card still works on the command and ignores the next one until
      // its block is out (150 ms for 40 blocks at most).
      //
      MicroSecondDelay (4000);
      return FALSE;
    }

    // The 8-bit (CMD21) pattern is checked through its CRC only.
    if ((Length == 64) && (CompareMem (Block, mTuningBlock4Bit, sizeof (mTuningBlock4Bit)) != 0)) {
      return FALSE;
    }
  }

  return TRUE;
}

/**
  Select the sampling method used for tuned buses (BSP execute_tuning
  switches v5p3x to the v4p6x method): 1x timing mode, sample point from
  the 64-step delay line SAMP_DL.
**/
STATIC
VOID
SetSampleDelay (
  IN SMHC    *Smhc,
  IN UINT32  Delay
  )
{
  MmioAnd32 (Smhc->Base + SMHC_NTSR, ~(NTSR_2X_MODE | NTSR_PH_MASK));
  MmioWrite32 (Smhc->Base + SMHC_CSDC, (MmioRead32 (Smhc->Base + SMHC_CSDC) & ~0xFU) | CSDC_CRC_DET_OTHER);
  MmioWrite32 (Smhc->Base + SMHC_SAMP_DL, SAMP_DL_SW_EN | (Delay & SAMP_DL_MASK));
}

/**
  Sweep the sample delay line with the tuning command and settle in the
  middle of the widest passing window (BSP sunxi_mmc_execute_tuning /
  get_best_sdly: 64 steps, a window needs at least 12).
**/
STATIC
EFI_STATUS
EFIAPI
SmhcExecuteTuning (
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN UINT16                TuningCommand
  )
{
  SMHC     *Smhc;
  UINT32   Delay;
  BOOLEAN  Pass[SAMP_DL_STEPS];
  UINT32   Start;
  UINT32   BestStart;
  UINT32   BestWidth;
  UINT32   Width;

  Smhc = SMHC_FROM_HOST (This);
  for (Delay = 0; Delay < SAMP_DL_STEPS; Delay++) {
    SetSampleDelay (Smhc, Delay);
    Pass[Delay] = TuningPass (Smhc, TuningCommand);
  }

  BestStart = 0;
  BestWidth = 0;
  for (Delay = 0; Delay < SAMP_DL_STEPS; ) {
    if (!Pass[Delay]) {
      Delay++;
      continue;
    }

    for (Start = Delay; (Delay < SAMP_DL_STEPS) && Pass[Delay]; Delay++) {
    }

    Width = Delay - Start;
    if (Width > BestWidth) {
      BestStart = Start;
      BestWidth = Width;
    }
  }

  DEBUG ((DEBUG_INFO, "%a: %a: CMD%u window %u..%u (%u of %u delay steps)\n", __func__, Smhc->Path,
    TuningCommand, BestStart, BestStart + BestWidth - 1, BestWidth, SAMP_DL_STEPS));
  if (BestWidth < SAMP_DL_MIN_WINDOW) {
    return EFI_DEVICE_ERROR;
  }

  SetSampleDelay (Smhc, BestStart + BestWidth / 2);
  return EFI_SUCCESS;
}

/**
  Leave the IO at 3.3 V for whoever comes next (OS, or BROM/BOOT0 after a
  reset), and the card too where its supply can be switched off: only a power
  cycle takes an SD card out of 1.8 V signalling.

  An always-on supply (shared with other parts of the board) leaves the card
  at 1.8 V until the board loses power, and so does a reset by the hardware
  watchdog. The next owner then has to recognize such a card, as
  SdMmcPassThruDxe does from the CMD6 function bits.
**/
STATIC
VOID
RestoreCard (
  IN SMHC  *Smhc
  )
{
  if (Smhc->Io18) {
    if (EFI_ERROR (PowerCycleCard (Smhc))) {
      DEBUG ((DEBUG_ERROR, "%a: %a: failed to restore SD signalling\n", __func__, Smhc->Path));
    }
  }
}

STATIC SMHC  *mSmhc[4];

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  RestoreCard ((SMHC *)Context);
}

STATIC
VOID
EFIAPI
OnResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mSmhc); Index++) {
    if (mSmhc[Index] != NULL) {
      RestoreCard (mSmhc[Index]);
    }
  }
}

STATIC
VOID
EFIAPI
OnResetNotificationProtocol (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_RESET_NOTIFICATION_PROTOCOL  *ResetNotify;

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiResetNotificationProtocolGuid, NULL, (VOID **)&ResetNotify))) {
    ResetNotify->RegisterResetNotify (ResetNotify, OnResetSystem);
    gBS->CloseEvent (Event);
  }
}

STATIC
BOOLEAN
SupplyAlwaysOn (
  IN CONST VOID   *Fdt,
  IN INT32        NodeOffset,
  IN CONST CHAR8  *Property
  )
{
  CONST UINT32  *Phandle;
  INT32         Length;
  INT32         Supply;

  Phandle = FdtGetProp (Fdt, NodeOffset, Property, &Length);
  if ((Phandle == NULL) || (Length != sizeof (*Phandle))) {
    return FALSE;
  }

  Supply = FdtNodeOffsetByPhandle (Fdt, SwapBytes32 (ReadUnaligned32 (Phandle)));
  return (Supply >= 0) && (FdtGetProp (Fdt, Supply, "regulator-always-on", NULL) != NULL);
}

STATIC
VOID
ReadCapability (
  IN SMHC        *Smhc,
  IN CONST VOID  *Fdt,
  IN INT32       NodeOffset
  )
{
  SD_MMC_HOST_CAPABILITY  *Cap;
  UINT32                  Value;

  Cap               = &Smhc->Host.Capability;
  Cap->MaxClockHz   = !EFI_ERROR (FdtHelperGetU32 (Fdt, NodeOffset, "max-frequency", &Value)) ? Value : 50000000;
  Cap->MaxBusWidth  = !EFI_ERROR (FdtHelperGetU32 (Fdt, NodeOffset, "bus-width", &Value)) ? (UINT8)Value : 1;
  Cap->NonRemovable = FdtGetProp (Fdt, NodeOffset, "non-removable", NULL) != NULL;
  Cap->NoSd         = FdtGetProp (Fdt, NodeOffset, "no-sd", NULL) != NULL;
  Cap->NoMmc        = FdtGetProp (Fdt, NodeOffset, "no-mmc", NULL) != NULL;
  Smhc->LowPower    = FdtGetProp (Fdt, NodeOffset, "sunxi-power-save-mode", NULL) != NULL;

  //
  // 1.8 V IO through the "mmc_1v8" pinctrl state (PF power-source),
  // unless the board fixes the IO voltage, or keeps the firmware out of
  // UHS-I ("no-1-8-v": board where UHS-I has not been made to work,
  // the OS still sees the sd-uhs-* capabilities).
  //
  Cap->Signal18 = (FdtDeviceStringIndex (Fdt, NodeOffset, "pinctrl-names", "mmc_1v8") >= 0) &&
                  (FdtGetProp (Fdt, NodeOffset, "sunxi-dis-signal-vol-sw", NULL) == NULL) &&
                  (FdtGetProp (Fdt, NodeOffset, "no-1-8-v", NULL) == NULL);

  Cap->Timing[SdMmcTimingLegacy] = TRUE;
  Cap->Timing[SdMmcTimingSdHs]   = FdtGetProp (Fdt, NodeOffset, "cap-sd-highspeed", NULL) != NULL;
  Cap->Timing[SdMmcTimingMmcHs]  = FdtGetProp (Fdt, NodeOffset, "cap-mmc-highspeed", NULL) != NULL;
  if (Cap->Signal18) {
    Cap->Timing[SdMmcTimingSdr12]  = TRUE;
    Cap->Timing[SdMmcTimingSdr25]  = TRUE;
    Cap->Timing[SdMmcTimingSdr50]  = FdtGetProp (Fdt, NodeOffset, "sd-uhs-sdr50", NULL) != NULL;
    Cap->Timing[SdMmcTimingSdr104] = FdtGetProp (Fdt, NodeOffset, "sd-uhs-sdr104", NULL) != NULL;
    Cap->Timing[SdMmcTimingDdr50]  = FdtGetProp (Fdt, NodeOffset, "sd-uhs-ddr50", NULL) != NULL;
  }

  //
  // Skip UEFI DDR52 when the slot runs a fixed 400 MHz HS200 module clock
  // (sample phases differ from 200 MHz DDR52); UEFI boots eMMC in 52 MHz SDR
  // and hands off 400 MHz + mmc-hs200-1_8v to the OS.
  //
  Cap->Timing[SdMmcTimingMmcDdr52] = (FdtGetProp (Fdt, NodeOffset, "mmc-ddr-1_8v", NULL) != NULL) &&
                                     (FdtGetProp (Fdt, NodeOffset, "mmc-hs200-1_8v", NULL) == NULL);
  //
  // mmc-hs200-1_8v / mmc-hs400-1_8v: not offered until verified on an eMMC
  // (HS400 also needs the data strobe delay line, EDSD / NTDL_HS400).
  //
}

/**
  Descriptor table for the IDMAC, uncached; without it the host runs PIO.
**/
STATIC
VOID
SetupDma (
  IN SMHC  *Smhc
  )
{
  VOID        *Table;
  VOID        *Mapping;
  UINTN       Pages;
  UINTN       Bytes;
  UINT32      Version;
  EFI_STATUS  Status;

  Version        = MmioRead32 (Smhc->Base + SMHC_SMCV) & SMCV_VERSION_MASK;
  Smhc->DmaShift = (Version >= SMCV_V5P3) ? 2 : 0;
  Pages          = EFI_SIZE_TO_PAGES (DES_COUNT * sizeof (SMHC_IDMA_DESC));
  Status         = DmaAllocateBuffer (EfiBootServicesData, Pages, &Table);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "%a: %a: no descriptor table (%r): PIO\n", __func__, Smhc->Path, Status));
    return;
  }

  Bytes  = EFI_PAGES_TO_SIZE (Pages);
  Status = DmaMap (MapOperationBusMasterCommonBuffer, Table, &Bytes, &Smhc->DescDevice, &Mapping);
  if (EFI_ERROR (Status) || (Bytes < EFI_PAGES_TO_SIZE (Pages)) ||
      (RShiftU64 (Smhc->DescDevice + Bytes - 1, Smhc->DmaShift) > MAX_UINT32))
  {
    DEBUG ((DEBUG_WARN, "%a: %a: descriptor table not reachable: PIO\n", __func__, Smhc->Path));
    if (!EFI_ERROR (Status)) {
      DmaUnmap (Mapping);
    }

    DmaFreeBuffer (Pages, Table);
    return;
  }

  ZeroMem (Table, Bytes);
  Smhc->Desc = Table;
  DEBUG ((DEBUG_INFO, "%a: %a: SMHC v%x, IDMAC descriptors at 0x%lx\n", __func__, Smhc->Path, Version,
    Smhc->DescDevice));
}

STATIC
VOID
EFIAPI
SmhcReady (
  IN CONST VOID  *Fdt,
  IN INT32       NodeOffset,
  IN VOID        *Context
  )
{
  SMHC        *Smhc;
  UINT64      Base;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;
  EFI_EVENT   Event;
  VOID        *Registration;
  UINTN       Index;
  BOOLEAN     Present;

  if (EFI_ERROR (FdtHelperGetReg (Fdt, NodeOffset, 0, &Base, NULL))) {
    return;
  }

  Smhc = AllocateZeroPool (sizeof (*Smhc));
  if (Smhc == NULL) {
    return;
  }

  Smhc->Signature = SMHC_SIGNATURE;
  Smhc->Base      = (UINTN)Base;
  Smhc->Fdt       = Fdt;
  FdtGetPath ((VOID *)Fdt, NodeOffset, Smhc->Path, sizeof (Smhc->Path));

  Status = FdtDeviceEnable (Fdt, NodeOffset);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: enable failed: %r\n", __func__, Smhc->Path, Status));
    FreePool (Smhc);
    return;
  }

  ReadCapability (Smhc, Fdt, NodeOffset);
  SetupDma (Smhc);
  FdtDeviceGetSupply (Fdt, NodeOffset, "vmmc", &Smhc->Vmmc);
  Smhc->VmmcAlwaysOn = SupplyAlwaysOn (Fdt, NodeOffset, "vmmc-supply");
  if (!Smhc->Host.Capability.NonRemovable && !EFI_ERROR (FdtDeviceGetGpio (Fdt, NodeOffset, "cd", 0, &Smhc->Cd))) {
    Smhc->HaveCd = !EFI_ERROR (Smhc->Cd.Provider->SetDirection (
                                                    Smhc->Cd.Provider,
                                                    Smhc->Cd.Cells,
                                                    Smhc->Cd.CellCount,
                                                    FdtGpioInput,
                                                    FALSE
                                                    ));
  }

  Smhc->Host.Revision            = SD_MMC_HOST_PROTOCOL_REVISION;
  Smhc->Host.Reset               = SmhcReset;
  Smhc->Host.CardPresent         = SmhcCardPresent;
  Smhc->Host.SetBus              = SmhcSetBus;
  Smhc->Host.SwitchSignalVoltage = SmhcSwitchSignalVoltage;
  Smhc->Host.ExecuteTuning       = SmhcExecuteTuning;
  Smhc->Host.Command             = SmhcCommand;

  // An empty removable slot may never receive a SetBus call before
  // ACPI is built. Prepare the parent clock with SDCLK still gated.
  if (UseUhsModule (Smhc) && !EFI_ERROR (SmhcCardPresent (&Smhc->Host, &Present)) && !Present) {
    UINT64  ModRate;

    Status = CardClock (Smhc, FALSE, FALSE);
    if (!EFI_ERROR (Status)) {
      Status = SetSdClock (Smhc, 400000, FALSE, &ModRate);
    }

    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "%a: %a: empty slot clock: %r\n", __func__, Smhc->Path, Status));
    }
  }

  //
  // The controller handle needs a device path of its own so that
  // ConnectController() recursion (BDS, Shell "connect -r") reaches it;
  // SdDxe / EmmcDxe append SD(0) / eMMC(0).
  //
  Smhc->ControllerPath.Vendor.Header.Type    = HARDWARE_DEVICE_PATH;
  Smhc->ControllerPath.Vendor.Header.SubType = HW_VENDOR_DP;
  SetDevicePathNodeLength (&Smhc->ControllerPath.Vendor, sizeof (Smhc->ControllerPath.Vendor) + sizeof (UINT64));
  CopyGuid (&Smhc->ControllerPath.Vendor.Guid, &gEfiCallerIdGuid);
  Smhc->ControllerPath.Base = Smhc->Base;
  SetDevicePathEndNode (&Smhc->ControllerPath.End);

  for (Index = 0; Index < ARRAY_SIZE (mSmhc); Index++) {
    if (mSmhc[Index] == NULL) {
      mSmhc[Index] = Smhc;
      break;
    }
  }

  gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK, OnExitBootServices, Smhc, &Event);

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gSdMmcHostProtocolGuid,
                  &Smhc->Host,
                  &gEfiDevicePathProtocolGuid,
                  &Smhc->ControllerPath,
                  NULL
                  );
  SmhcCardPresent (&Smhc->Host, &Present);
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (%a, card %a, max %u Hz, %u-bit%a%a%a%a): %r\n", __func__, Smhc->Path, Base,
    Smhc->Host.Capability.NonRemovable ? "non-removable" : (Smhc->HaveCd ? "card detect" : "no card detect"),
    Present ? "present" : "absent", Smhc->Host.Capability.MaxClockHz, Smhc->Host.Capability.MaxBusWidth,
    Smhc->Host.Capability.Signal18 ? ", 1.8 V" : "",
    Smhc->Host.Capability.Timing[SdMmcTimingSdr104] ? ", SDR104" : "",
    Smhc->Host.Capability.Timing[SdMmcTimingDdr50] ? ", DDR50" : "",
    (Smhc->Vmmc != NULL) ? ", vmmc" : "", Status));

  // Registered once, on the first controller.
  if (Index == 0) {
    gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnResetNotificationProtocol, NULL, &Event);
    gBS->RegisterProtocolNotify (&gEfiResetNotificationProtocolGuid, Event, &Registration);
    gBS->SignalEvent (Event);
  }
}

EFI_STATUS
EFIAPI
SunxiSmhcDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  NodeOffset;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (NodeOffset = FdtHelperFindCompatible (Fdt, -1, mCompatibles, NULL);
       NodeOffset >= 0;
       NodeOffset = FdtHelperFindCompatible (Fdt, NodeOffset, mCompatibles, NULL))
  {
    FdtDeviceWhenReady (Fdt, NodeOffset, SmhcReady, NULL);
  }

  return EFI_SUCCESS;
}
