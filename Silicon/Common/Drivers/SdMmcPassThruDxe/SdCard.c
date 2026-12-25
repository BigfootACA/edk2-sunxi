/** @file
  SD memory card bring-up: identification, UHS-I voltage switch, bus width
  and bus speed mode (SD Physical Layer Simplified Spec 3.0x: 4.2 card
  identification, 4.2.4 / 4.2.4.2 voltage switch, 4.3.10 CMD6, 4.2.4.5
  tuning). Same mode-selection rules as MdeModulePkg SdMmcPciHcDxe
  (SdDevice.c).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "SdMmcPassThruDxe.h"

#define OCR_BUSY          BIT31   // power-up done
#define OCR_CCS           BIT30   // high capacity (response) / HCS (argument)
#define OCR_XPC           BIT28
#define OCR_S18           BIT24   // S18R (argument) / S18A (response)
#define OCR_VOLTAGE_MASK  0x00FF8000

//
// CMD6 group 1 (access mode / bus speed) functions.
//
#define SD_FUNC_SDR12_DS    0
#define SD_FUNC_SDR25_HS    1
#define SD_FUNC_SDR50       2
#define SD_FUNC_SDR104      3
#define SD_FUNC_DDR50       4

STATIC
EFI_STATUS
AppCommand (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  UINT16                    Rca,
  IN  UINT16                    Index,
  IN  UINT32                    Argument,
  IN  EFI_SD_MMC_RESPONSE_TYPE  ResponseType,
  OUT UINT32                    *Response
  )
{
  EFI_STATUS  Status;

  Status = CardCommand (Private, 55, (UINT32)Rca << 16, SdMmcCommandTypeAc, SdMmcResponseTypeR1, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return CardCommand (
           Private,
           Index,
           Argument,
           (Index == 41) ? SdMmcCommandTypeBcr : SdMmcCommandTypeAc,
           ResponseType,
           Response
           );
}

/**
  CMD6. Mode 0 checks, mode 1 switches; only group 1 (bus speed) is changed.
  Status is the 64-byte switch status, big-endian as sent by the card.
**/
STATIC
EFI_STATUS
SdSwitch (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  BOOLEAN                   Set,
  IN  UINT8                     Function,
  OUT UINT8                     *SwitchStatus
  )
{
  UINT32  Argument;

  Argument = (Set ? BIT31 : 0) | 0x00FFFFF0 | (Function & 0xF);
  return CardReadData (Private, 6, Argument, SwitchStatus, 64);
}

STATIC
VOID
PickTiming (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  BOOLEAN                   Uhs,
  IN  UINT8                     CardFunctions,       // switch status byte 13: group 1 support
  IN  CONST BOOLEAN             *Failed,             // timings that did not work, by SD_MMC_HOST_TIMING
  OUT SD_MMC_HOST_TIMING        *Timing,
  OUT UINT8                     *Function,
  OUT UINT32                    *ClockHz
  )
{
  BOOLEAN  Cap[SdMmcTimingMax];
  UINTN    Index;

  for (Index = 0; Index < SdMmcTimingMax; Index++) {
    Cap[Index] = Private->Host->Capability.Timing[Index] && !Failed[Index];
  }

  if (Uhs) {
    if (Cap[SdMmcTimingSdr104] && ((CardFunctions & BIT3) != 0)) {
      *Timing = SdMmcTimingSdr104;
      *Function = SD_FUNC_SDR104;
      *ClockHz = 208000000;
    } else if (Cap[SdMmcTimingSdr50] && ((CardFunctions & BIT2) != 0)) {
      // Before DDR50: same throughput, and tuning proves the sampling point.
      *Timing = SdMmcTimingSdr50;
      *Function = SD_FUNC_SDR50;
      *ClockHz = 100000000;
    } else if (Cap[SdMmcTimingDdr50] && ((CardFunctions & BIT4) != 0)) {
      *Timing = SdMmcTimingDdr50;
      *Function = SD_FUNC_DDR50;
      *ClockHz = 50000000;
    } else if ((CardFunctions & BIT1) != 0) {
      *Timing = SdMmcTimingSdr25;
      *Function = SD_FUNC_SDR25_HS;
      *ClockHz = 50000000;
    } else {
      *Timing = SdMmcTimingSdr12;
      *Function = SD_FUNC_SDR12_DS;
      *ClockHz = 25000000;
    }
  } else if (Cap[SdMmcTimingSdHs] && ((CardFunctions & BIT1) != 0)) {
    *Timing = SdMmcTimingSdHs;
    *Function = SD_FUNC_SDR25_HS;
    *ClockHz = 50000000;
  } else {
    *Timing = SdMmcTimingLegacy;
    *Function = SD_FUNC_SDR12_DS;
    *ClockHz = 25000000;
  }
}

STATIC
EFI_STATUS
SdCardBringUp (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN BOOLEAN                   AllowUhs
  )
{
  SD_MMC_HOST_PROTOCOL  *Host;
  EFI_STATUS            Status;
  UINT32                Response[4];
  UINT32                Ocr;
  UINT32                Argument;
  UINT16                Rca;
  BOOLEAN               V2;
  BOOLEAN               TryUhs;
  BOOLEAN               Uhs;
  BOOLEAN               NoIoSwitch;
  UINTN                 Retry;
  UINT8                 SwitchStatus[64];
  UINT8                 CardFunctions;
  SD_MMC_HOST_TIMING    Timing;
  UINT8                 Function;
  UINT32                ClockHz;
  BOOLEAN               Failed[SdMmcTimingMax];

  Host   = Private->Host;
  ZeroMem (Failed, sizeof (Failed));
  NoIoSwitch = FALSE;
  TryUhs = AllowUhs && Host->Capability.Signal18 &&
           (Host->Capability.Timing[SdMmcTimingSdr50] ||
            Host->Capability.Timing[SdMmcTimingSdr104] ||
            Host->Capability.Timing[SdMmcTimingDdr50]);

Again:
  //
  // Start from a power cycle where the host can do one: only removing power
  // takes a card out of 1.8 V signalling. Otherwise see the CMD6 check below.
  //
  Status = Host->Reset (Host, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CardCommand (Private, 0, 0, SdMmcCommandTypeBc, SdMmcResponseTypeR1, NULL);

  // CMD8: 2.7-3.6 V, check pattern 0xAA. No answer: SD 1.x (or not SD).
  Status = CardCommand (Private, 8, 0x1AA, SdMmcCommandTypeBcr, SdMmcResponseTypeR7, Response);
  V2     = !EFI_ERROR (Status) && ((Response[0] & 0xFFF) == 0x1AA);

  // ACMD41 inquiry: an MMC/eMMC does not answer CMD55.
  Status = AppCommand (Private, 0, 41, 0, SdMmcResponseTypeR3, &Ocr);
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  Argument = (Ocr & OCR_VOLTAGE_MASK) | (V2 ? (OCR_CCS | OCR_XPC) : 0) | ((V2 && TryUhs) ? OCR_S18 : 0);
  for (Retry = 0; ; Retry++) {
    Status = AppCommand (Private, 0, 41, Argument, SdMmcResponseTypeR3, &Ocr);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if ((Ocr & OCR_BUSY) != 0) {
      break;
    }

    if (Retry >= 100) {
      DEBUG ((DEBUG_ERROR, "%a: card stays busy (OCR 0x%08x)\n", __func__, Ocr));
      return EFI_TIMEOUT;
    }

    gBS->Stall (10 * 1000);
  }

  Uhs = V2 && TryUhs && ((Ocr & OCR_S18) != 0);
  DEBUG ((DEBUG_INFO, "%a: OCR 0x%08x (%a%a)\n", __func__, Ocr,
    V2 ? (((Ocr & OCR_CCS) != 0) ? "SDHC/SDXC" : "SDSC v2") : "SD v1",
    Uhs ? ", 1.8 V signalling accepted" : ""));

  if (Uhs) {
    Status = Host->SwitchSignalVoltage (Host, FALSE);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "%a: 1.8 V switch failed (%r), staying at 3.3 V\n", __func__, Status));
      TryUhs = FALSE;
      goto Again;
    }
  }

  Status = CardCommand (Private, 2, 0, SdMmcCommandTypeBcr, SdMmcResponseTypeR2, Response);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = CardCommand (Private, 3, 0, SdMmcCommandTypeBcr, SdMmcResponseTypeR6, Response);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Rca    = (UINT16)(Response[0] >> 16);
  Status = CardCommand (Private, 7, (UINT32)Rca << 16, SdMmcCommandTypeAc, SdMmcResponseTypeR1b, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // 4-bit bus (every SD memory card supports it; UHS-I requires it).
  //
  if (Host->Capability.MaxBusWidth >= 4) {
    Status = AppCommand (Private, Rca, 6, 2, SdMmcResponseTypeR1, Response);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = SetBus (Private, 25000000, 4, Uhs ? SdMmcTimingSdr12 : SdMmcTimingLegacy);
  } else {
    Status = SetBus (Private, 25000000, 1, Uhs ? SdMmcTimingSdr12 : SdMmcTimingLegacy);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Bus speed mode: CMD6 exists from SD 1.10 on, so not on SD v1 cards
  // without CMD8 (same simplification as SdMmcPciHcDxe).
  //
  ZeroMem (SwitchStatus, sizeof (SwitchStatus));
  if (V2) {
    Status = SdSwitch (Private, FALSE, 0xF, SwitchStatus);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  CardFunctions = SwitchStatus[13];

  //
  // A card left at 1.8 V by an earlier boot answers S18A = 0. It reports
  // SDR50, SDR104 and DDR50 only while it signals at 1.8 V, so these bits
  // tell it apart from a card without UHS-I (Linux does the same check).
  // The IO has to follow the card also after a failed UHS-I attempt, when
  // the host could not remove power: then only the fast modes are left out.
  //
  if (!Uhs && V2 && Host->Capability.Signal18 && !NoIoSwitch && ((CardFunctions & (BIT2 | BIT3 | BIT4)) != 0)) {
    Status = Host->SwitchSignalVoltage (Host, TRUE);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "%a: IO to 1.8 V failed (%r), staying at 3.3 V\n", __func__, Status));
      NoIoSwitch = TRUE;
      TryUhs     = FALSE;
      goto Again;
    }

    DEBUG ((DEBUG_INFO, "%a: card is already at 1.8 V%a\n", __func__, TryUhs ? "" : ", slow modes only"));
    Uhs = TRUE;
    if (!TryUhs) {
      Failed[SdMmcTimingSdr104] = TRUE;
      Failed[SdMmcTimingSdr50]  = TRUE;
      Failed[SdMmcTimingDdr50]  = TRUE;
    }

    Status = SetBus (Private, 25000000, Private->BusWidth, SdMmcTimingSdr12);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  //
  // Fastest common mode first; a UHS mode that cannot be tuned is dropped
  // and the next one tried, still at 1.8 V (CMD6 works from any bus speed
  // mode once the clock is back to 25 MHz).
  //
  for ( ; ; ) {
    PickTiming (Private, Uhs, CardFunctions, Failed, &Timing, &Function, &ClockHz);
    if (V2 && (Function != SD_FUNC_SDR12_DS)) {
      Status = SdSwitch (Private, TRUE, Function, SwitchStatus);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      if ((SwitchStatus[16] & 0xF) != Function) {
        DEBUG ((DEBUG_WARN, "%a: card refused bus speed function %u\n", __func__, Function));
        Timing  = Uhs ? SdMmcTimingSdr12 : SdMmcTimingLegacy;
        ClockHz = 25000000;
      }
    }

    Status = SetBus (Private, ClockHz, Private->BusWidth, Timing);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if ((Timing == SdMmcTimingSdr104) || (Timing == SdMmcTimingSdr50)) {
      Status = Host->ExecuteTuning (Host, 19);
    } else if (V2 && (Timing != SdMmcTimingLegacy) && (Timing != SdMmcTimingSdr12)) {
      // No tuning: prove the data path with one 64-byte read (CMD6 query).
      Status = SdSwitch (Private, FALSE, 0xF, SwitchStatus);
    } else {
      break;
    }

    if (!EFI_ERROR (Status)) {
      break;
    }

    DEBUG ((DEBUG_WARN, "%a: %a does not work (%r): trying a slower mode\n", __func__, TimingName (Timing), Status));
    Failed[Timing] = TRUE;
    Status         = SetBus (Private, 25000000, Private->BusWidth, SdMmcTimingSdr12);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
SdCardInit (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private
  )
{
  EFI_STATUS  Status;

  Status = SdCardBringUp (Private, TRUE);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND) && Private->Host->Capability.Signal18) {
    //
    // A UHS-I attempt that went wrong after the voltage switch can leave
    // the card unresponsive: power cycle (back to 3.3 V) and use the
    // 3.3 V modes.
    //
    DEBUG ((DEBUG_WARN, "%a: bring-up failed (%r): again without UHS-I\n", __func__, Status));
    Status = SdCardBringUp (Private, FALSE);
  }

  return Status;
}
