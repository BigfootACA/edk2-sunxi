/** @file
  SD_MMC_HOST_PROTOCOL: what an SD/MMC host controller that is not SDHCI
  provides to SdMmcPassThruDxe. One protocol instance is one slot.

  The bus layer owns the card protocol (identification, CMD6 / EXT_CSD
  switches, which timing to use); the host owns everything electrical:
  clocks and sampling phases for a timing, the IO voltage switch around
  CMD11, and how tuning is done.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SD_MMC_HOST_H_
#define SD_MMC_HOST_H_

#include <Uefi/UefiBaseType.h>
#include <Protocol/SdMmcPassThru.h>

#define SD_MMC_HOST_PROTOCOL_GUID \
  { 0x4077f445, 0xd921, 0x4bcf, { 0xb9, 0x4b, 0x0d, 0x36, 0x26, 0x48, 0x7b, 0x0f } }

#define SD_MMC_HOST_PROTOCOL_REVISION  0x00010000

typedef struct _SD_MMC_HOST_PROTOCOL SD_MMC_HOST_PROTOCOL;

//
// Bus timings, as the host must configure them (sampling phases, DDR,
// HS400 strobe). Clock and bus width are set separately.
//
typedef enum {
  SdMmcTimingLegacy,      // SD default speed / MMC backward compatible, up to 25/26 MHz
  SdMmcTimingSdHs,        // SD high speed, 3.3 V, up to 50 MHz
  SdMmcTimingSdr12,       // UHS-I, 1.8 V
  SdMmcTimingSdr25,
  SdMmcTimingSdr50,
  SdMmcTimingSdr104,
  SdMmcTimingDdr50,
  SdMmcTimingMmcHs,       // MMC high speed, up to 52 MHz
  SdMmcTimingMmcDdr52,
  SdMmcTimingMmcHs200,
  SdMmcTimingMmcHs400,
  SdMmcTimingMax
} SD_MMC_HOST_TIMING;

typedef struct {
  UINT32     MaxClockHz;
  UINT8      MaxBusWidth;           // 1, 4 or 8
  BOOLEAN    NonRemovable;
  BOOLEAN    NoSd;                  // DT no-sd: do not probe SD cards
  BOOLEAN    NoMmc;                 // DT no-mmc
  BOOLEAN    Signal18;              // can switch the IO to 1.8 V (UHS-I)
  //
  // Timings beyond SdHs/MmcHs the host (and board, per DT) supports.
  // Indexed by SD_MMC_HOST_TIMING.
  //
  BOOLEAN    Timing[SdMmcTimingMax];
} SD_MMC_HOST_CAPABILITY;

/**
  Bring the slot to its initial state: card powered (power cycled when
  PowerCycle and the host can), IO at 3.3 V, 1-bit bus, legacy timing,
  400 kHz clock running.
**/
typedef
EFI_STATUS
(EFIAPI *SD_MMC_HOST_RESET)(
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN BOOLEAN               PowerCycle
  );

typedef
EFI_STATUS
(EFIAPI *SD_MMC_HOST_CARD_PRESENT)(
  IN  SD_MMC_HOST_PROTOCOL  *This,
  OUT BOOLEAN               *Present
  );

/**
  Program the bus: card clock (0 stops it), width and timing, in one step
  so the host can pick phases for the combination.
**/
typedef
EFI_STATUS
(EFIAPI *SD_MMC_HOST_SET_BUS)(
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN UINT32                ClockHz,
  IN UINT8                 BusWidth,
  IN SD_MMC_HOST_TIMING    Timing
  );

/**
  SD UHS-I voltage switch: send CMD11 and, if the card accepts it, switch
  the IO to 1.8 V with the clock handling the spec requires. On failure the
  card is in an undefined state; the caller resets it and stays at 3.3 V.

  @param[in] CardAt18  The card already signals at 1.8 V (left there by an
                       earlier boot, and its supply cannot be switched off):
                       only switch the IO of the host, without CMD11, which
                       such a card does not accept.
**/
typedef
EFI_STATUS
(EFIAPI *SD_MMC_HOST_SWITCH_SIGNAL_VOLTAGE)(
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN BOOLEAN               CardAt18
  );

/**
  Find a working sampling point for the current SDR50/SDR104/HS200 bus,
  using TuningCommand (19 for SD, 21 for MMC) as the test transfer.
**/
typedef
EFI_STATUS
(EFIAPI *SD_MMC_HOST_EXECUTE_TUNING)(
  IN SD_MMC_HOST_PROTOCOL  *This,
  IN UINT16                TuningCommand
  );

/**
  Run one command with its data phase (InDataBuffer: card to host,
  OutDataBuffer: host to card; lengths in bytes, a multiple of the block
  size: 512, or the whole transfer when smaller). SD CMD18/CMD25 not
  preceded by CMD23 end with an automatic CMD12.
**/
typedef
EFI_STATUS
(EFIAPI *SD_MMC_HOST_COMMAND)(
  IN     SD_MMC_HOST_PROTOCOL                 *This,
  IN OUT EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  *Packet
  );

struct _SD_MMC_HOST_PROTOCOL {
  UINT64                               Revision;
  SD_MMC_HOST_CAPABILITY               Capability;
  SD_MMC_HOST_RESET                    Reset;
  SD_MMC_HOST_CARD_PRESENT             CardPresent;
  SD_MMC_HOST_SET_BUS                  SetBus;
  SD_MMC_HOST_SWITCH_SIGNAL_VOLTAGE    SwitchSignalVoltage;
  SD_MMC_HOST_EXECUTE_TUNING           ExecuteTuning;
  SD_MMC_HOST_COMMAND                  Command;
};

extern EFI_GUID  gSdMmcHostProtocolGuid;

#endif
