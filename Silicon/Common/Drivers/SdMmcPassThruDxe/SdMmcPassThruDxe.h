/** @file
  SdMmcPassThruDxe: SD/eMMC card bring-up on an SD_MMC_HOST_PROTOCOL host and
  EFI_SD_MMC_PASS_THRU_PROTOCOL for MdeModulePkg's SdDxe / EmmcDxe.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SD_MMC_PASS_THRU_DXE_H_
#define SD_MMC_PASS_THRU_DXE_H_

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DriverBinding.h>
#include <Protocol/SdMmcHost.h>
#include <Protocol/SdMmcPassThru.h>

typedef enum {
  CardTypeNone,
  CardTypeSd,
  CardTypeEmmc
} CARD_TYPE;

#define SD_MMC_PASS_THRU_SIGNATURE  SIGNATURE_32 ('S', 'D', 'P', 'T')

#define CARD_POLL_PERIOD  EFI_TIMER_PERIOD_MILLISECONDS (200)

typedef struct {
  UINT32                           Signature;
  EFI_HANDLE                       Controller;
  SD_MMC_HOST_PROTOCOL             *Host;
  EFI_SD_MMC_PASS_THRU_PROTOCOL    PassThru;
  CARD_TYPE                        CardType;
  BOOLEAN                          Present;       // card detect state last acted on
  UINT8                            Debounce;      // polls that disagreed with Present
  EFI_EVENT                        PollEvent;     // removable slots: card detect polling
  SD_MMC_HOST_TIMING               Timing;
  UINT8                            BusWidth;
  UINT32                           ClockHz;
} SD_MMC_PASS_THRU_PRIVATE;

#define PRIVATE_FROM_PASS_THRU(a)  CR (a, SD_MMC_PASS_THRU_PRIVATE, PassThru, SD_MMC_PASS_THRU_SIGNATURE)

//
// Command helpers (SdMmcPassThruDxe.c).
//
EFI_STATUS
CardCommand (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  UINT16                    Index,
  IN  UINT32                    Argument,
  IN  EFI_SD_MMC_COMMAND_TYPE   Type,
  IN  EFI_SD_MMC_RESPONSE_TYPE  ResponseType,
  OUT UINT32                    *Response OPTIONAL      // 4 words for R2, else 1
  );

EFI_STATUS
CardReadData (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  UINT16                    Index,
  IN  UINT32                    Argument,
  OUT VOID                      *Buffer,
  IN  UINT32                    Length
  );

EFI_STATUS
SetBus (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT32                    ClockHz,
  IN UINT8                     BusWidth,
  IN SD_MMC_HOST_TIMING        Timing
  );

CONST CHAR8 *
TimingName (
  IN SD_MMC_HOST_TIMING  Timing
  );

//
// SdCard.c / Emmc.c: identify the card and bring the bus to its fastest
// supported mode. EFI_NOT_FOUND: no card of that kind.
//
EFI_STATUS
SdCardInit (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private
  );

EFI_STATUS
EmmcInit (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private
  );

#endif
