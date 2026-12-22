/** @file
  eMMC bring-up: identification and bus mode (JEDEC JESD84-B51: 6.4 device
  identification, 6.6.2 HS200 / 6.6.2.3 HS400 / 6.6.4 DDR52 selection,
  7.4 EXT_CSD). Same RCA as MdeModulePkg SdMmcPciHcDxe (slot + 1), which
  EmmcDxe relies on.

  HS200 / HS400 / DDR52 are used only when the host reports them; the IO
  voltage of an eMMC is fixed by the board (no switch as on SD).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "SdMmcPassThruDxe.h"

#define EMMC_RCA  1

#define EXT_CSD_BUS_WIDTH      183
#define EXT_CSD_HS_TIMING      185
#define EXT_CSD_REV            192
#define EXT_CSD_CARD_TYPE      196

#define CARD_TYPE_HS26         BIT0
#define CARD_TYPE_HS52         BIT1
#define CARD_TYPE_DDR52_18_3V  BIT2
#define CARD_TYPE_HS200_18V    BIT4
#define CARD_TYPE_HS400_18V    BIT6

#define BUS_WIDTH_1            0
#define BUS_WIDTH_4            1
#define BUS_WIDTH_8            2
#define BUS_WIDTH_4_DDR        5
#define BUS_WIDTH_8_DDR        6

#define HS_TIMING_LEGACY       0
#define HS_TIMING_HS           1
#define HS_TIMING_HS200        2
#define HS_TIMING_HS400        3

#define R1_SWITCH_ERROR        BIT7

/**
  CMD6 (write byte) and check the result with CMD13.
**/
STATIC
EFI_STATUS
EmmcSwitch (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT8                     Index,
  IN UINT8                     Value
  )
{
  EFI_STATUS  Status;
  UINT32      CardStatus;

  Status = CardCommand (
             Private,
             6,
             (3U << 24) | ((UINT32)Index << 16) | ((UINT32)Value << 8),
             SdMmcCommandTypeAc,
             SdMmcResponseTypeR1b,
             NULL
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = CardCommand (Private, 13, EMMC_RCA << 16, SdMmcCommandTypeAc, SdMmcResponseTypeR1, &CardStatus);
  if (!EFI_ERROR (Status) && ((CardStatus & R1_SWITCH_ERROR) != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: EXT_CSD[%u] = %u refused\n", __func__, Index, Value));
    Status = EFI_DEVICE_ERROR;
  }

  return Status;
}

STATIC
EFI_STATUS
SwitchWidth (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT8                     Width,
  IN BOOLEAN                   Ddr
  )
{
  UINT8  Value;

  Value = (Width == 8) ? (Ddr ? BUS_WIDTH_8_DDR : BUS_WIDTH_8) :
          (Width == 4) ? (Ddr ? BUS_WIDTH_4_DDR : BUS_WIDTH_4) : BUS_WIDTH_1;
  return EmmcSwitch (Private, EXT_CSD_BUS_WIDTH, Value);
}

STATIC
EFI_STATUS
EmmcHs200 (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT8                     Width
  )
{
  EFI_STATUS  Status;

  Status = SwitchWidth (Private, Width, FALSE);
  if (!EFI_ERROR (Status)) {
    Status = EmmcSwitch (Private, EXT_CSD_HS_TIMING, HS_TIMING_HS200);
  }

  if (!EFI_ERROR (Status)) {
    Status = SetBus (Private, 200000000, Width, SdMmcTimingMmcHs200);
  }

  if (!EFI_ERROR (Status)) {
    Status = Private->Host->ExecuteTuning (Private->Host, 21);
  }

  return Status;
}

/**
  HS400 is entered from tuned HS200 through HS (JESD84-B51 6.6.2.3).
**/
STATIC
EFI_STATUS
EmmcHs400 (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private
  )
{
  EFI_STATUS  Status;

  Status = EmmcHs200 (Private, 8);
  if (!EFI_ERROR (Status)) {
    Status = EmmcSwitch (Private, EXT_CSD_HS_TIMING, HS_TIMING_HS);
  }

  if (!EFI_ERROR (Status)) {
    Status = SetBus (Private, 52000000, 8, SdMmcTimingMmcHs);
  }

  if (!EFI_ERROR (Status)) {
    Status = SwitchWidth (Private, 8, TRUE);
  }

  if (!EFI_ERROR (Status)) {
    Status = EmmcSwitch (Private, EXT_CSD_HS_TIMING, HS_TIMING_HS400);
  }

  if (!EFI_ERROR (Status)) {
    Status = SetBus (Private, 200000000, 8, SdMmcTimingMmcHs400);
  }

  return Status;
}

STATIC
EFI_STATUS
EmmcDdr52 (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT8                     Width
  )
{
  EFI_STATUS  Status;

  Status = SwitchWidth (Private, Width, FALSE);
  if (!EFI_ERROR (Status)) {
    Status = EmmcSwitch (Private, EXT_CSD_HS_TIMING, HS_TIMING_HS);
  }

  if (!EFI_ERROR (Status)) {
    Status = SetBus (Private, 52000000, Width, SdMmcTimingMmcHs);
  }

  if (!EFI_ERROR (Status)) {
    Status = SwitchWidth (Private, Width, TRUE);
  }

  if (!EFI_ERROR (Status)) {
    Status = SetBus (Private, 52000000, Width, SdMmcTimingMmcDdr52);
  }

  return Status;
}

STATIC
EFI_STATUS
EmmcHs (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT8                     Width,
  IN UINT8                     CardType
  )
{
  EFI_STATUS  Status;

  Status = SwitchWidth (Private, Width, FALSE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((CardType & (CARD_TYPE_HS26 | CARD_TYPE_HS52)) == 0) {
    return SetBus (Private, 26000000, Width, SdMmcTimingLegacy);
  }

  Status = EmmcSwitch (Private, EXT_CSD_HS_TIMING, HS_TIMING_HS);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return SetBus (Private, ((CardType & CARD_TYPE_HS52) != 0) ? 52000000 : 26000000, Width, SdMmcTimingMmcHs);
}

EFI_STATUS
EmmcInit (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private
  )
{
  SD_MMC_HOST_PROTOCOL  *Host;
  CONST BOOLEAN         *Cap;
  EFI_STATUS            Status;
  UINT32                Response[4];
  UINT32                Ocr;
  UINTN                 Retry;
  UINT8                 *ExtCsd;
  UINT8                 CardType;
  UINT8                 Width;

  Host   = Private->Host;
  Cap    = Host->Capability.Timing;
  Status = Host->Reset (Host, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CardCommand (Private, 0, 0, SdMmcCommandTypeBc, SdMmcResponseTypeR1, NULL);

  // CMD1: sector mode, 1.70-1.95 V and 2.7-3.6 V.
  for (Retry = 0; ; Retry++) {
    Status = CardCommand (Private, 1, 0x40FF8080, SdMmcCommandTypeBcr, SdMmcResponseTypeR3, &Ocr);
    if (EFI_ERROR (Status)) {
      return EFI_NOT_FOUND;
    }

    if ((Ocr & BIT31) != 0) {
      break;
    }

    if (Retry >= 100) {
      return EFI_TIMEOUT;
    }

    gBS->Stall (10 * 1000);
  }

  Status = CardCommand (Private, 2, 0, SdMmcCommandTypeBcr, SdMmcResponseTypeR2, Response);
  if (!EFI_ERROR (Status)) {
    Status = CardCommand (Private, 3, EMMC_RCA << 16, SdMmcCommandTypeAc, SdMmcResponseTypeR1, NULL);
  }

  if (!EFI_ERROR (Status)) {
    Status = CardCommand (Private, 7, EMMC_RCA << 16, SdMmcCommandTypeAc, SdMmcResponseTypeR1b, NULL);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  ExtCsd = AllocatePool (512);
  if (ExtCsd == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = CardReadData (Private, 8, 0, ExtCsd, 512);
  if (EFI_ERROR (Status)) {
    FreePool (ExtCsd);
    return Status;
  }

  CardType = ExtCsd[EXT_CSD_CARD_TYPE];
  DEBUG ((DEBUG_INFO, "%a: OCR 0x%08x, EXT_CSD rev %u, card type 0x%02x\n", __func__, Ocr, ExtCsd[EXT_CSD_REV], CardType));
  FreePool (ExtCsd);

  Width = MIN (Host->Capability.MaxBusWidth, 8);
  if (Width == 0) {
    Width = 1;
  }

  //
  // Fastest first; on failure fall back to HS (re-entered from scratch, as
  // a failed timing switch leaves the device unspecified).
  //
  if ((Width == 8) && Cap[SdMmcTimingMmcHs400] && Cap[SdMmcTimingMmcHs200] && ((CardType & CARD_TYPE_HS400_18V) != 0)) {
    Status = EmmcHs400 (Private);
  } else if ((Width >= 4) && Cap[SdMmcTimingMmcHs200] && ((CardType & CARD_TYPE_HS200_18V) != 0)) {
    Status = EmmcHs200 (Private, Width);
  } else if ((Width >= 4) && Cap[SdMmcTimingMmcDdr52] && ((CardType & CARD_TYPE_DDR52_18_3V) != 0)) {
    Status = EmmcDdr52 (Private, Width);
  } else {
    return EmmcHs (Private, Width, CardType);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "%a: %a failed (%r): falling back to HS\n", __func__, TimingName (Private->Timing), Status));
    Status = Host->Reset (Host, TRUE);
    if (!EFI_ERROR (Status)) {
      Host->Capability.Timing[SdMmcTimingMmcHs400]  = FALSE;
      Host->Capability.Timing[SdMmcTimingMmcHs200]  = FALSE;
      Host->Capability.Timing[SdMmcTimingMmcDdr52]  = FALSE;
      Status = EmmcInit (Private);
    }
  }

  return Status;
}
