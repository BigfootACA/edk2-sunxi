/** @file
  SdMmcPassThruDxe: UEFI driver for handles carrying SD_MMC_HOST_PROTOCOL.
  Start() brings the card up (SdCard.c / Emmc.c) and installs
  EFI_SD_MMC_PASS_THRU_PROTOCOL (one slot) on the controller handle, which
  MdeModulePkg's SdDxe / EmmcDxe then bind to.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "SdMmcPassThruDxe.h"

STATIC CONST CHAR8 *CONST  mTimingNames[SdMmcTimingMax] = {
  "legacy", "SD HS", "SDR12", "SDR25", "SDR50", "SDR104", "DDR50",
  "MMC HS", "DDR52", "HS200", "HS400"
};

CONST CHAR8 *
TimingName (
  IN SD_MMC_HOST_TIMING  Timing
  )
{
  return (Timing < SdMmcTimingMax) ? mTimingNames[Timing] : "?";
}

EFI_STATUS
CardCommand (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  UINT16                    Index,
  IN  UINT32                    Argument,
  IN  EFI_SD_MMC_COMMAND_TYPE   Type,
  IN  EFI_SD_MMC_RESPONSE_TYPE  ResponseType,
  OUT UINT32                    *Response OPTIONAL
  )
{
  EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  Packet;
  EFI_SD_MMC_COMMAND_BLOCK             CmdBlk;
  EFI_SD_MMC_STATUS_BLOCK              StatusBlk;
  EFI_STATUS                           Status;

  ZeroMem (&Packet, sizeof (Packet));
  ZeroMem (&CmdBlk, sizeof (CmdBlk));
  ZeroMem (&StatusBlk, sizeof (StatusBlk));
  CmdBlk.CommandIndex    = Index;
  CmdBlk.CommandArgument = Argument;
  CmdBlk.CommandType     = Type;
  CmdBlk.ResponseType    = ResponseType;
  Packet.SdMmcCmdBlk     = &CmdBlk;
  Packet.SdMmcStatusBlk  = &StatusBlk;
  Packet.Timeout         = EFI_TIMER_PERIOD_SECONDS (1);

  Status = Private->Host->Command (Private->Host, &Packet);
  if (!EFI_ERROR (Status) && (Response != NULL)) {
    Response[0] = StatusBlk.Resp0;
    if (ResponseType == SdMmcResponseTypeR2) {
      Response[1] = StatusBlk.Resp1;
      Response[2] = StatusBlk.Resp2;
      Response[3] = StatusBlk.Resp3;
    }
  }

  return Status;
}

EFI_STATUS
CardReadData (
  IN  SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN  UINT16                    Index,
  IN  UINT32                    Argument,
  OUT VOID                      *Buffer,
  IN  UINT32                    Length
  )
{
  EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  Packet;
  EFI_SD_MMC_COMMAND_BLOCK             CmdBlk;
  EFI_SD_MMC_STATUS_BLOCK              StatusBlk;

  ZeroMem (&Packet, sizeof (Packet));
  ZeroMem (&CmdBlk, sizeof (CmdBlk));
  ZeroMem (&StatusBlk, sizeof (StatusBlk));
  CmdBlk.CommandIndex     = Index;
  CmdBlk.CommandArgument  = Argument;
  CmdBlk.CommandType      = SdMmcCommandTypeAdtc;
  CmdBlk.ResponseType     = SdMmcResponseTypeR1;
  Packet.SdMmcCmdBlk      = &CmdBlk;
  Packet.SdMmcStatusBlk   = &StatusBlk;
  Packet.InDataBuffer     = Buffer;
  Packet.InTransferLength = Length;
  Packet.Timeout          = EFI_TIMER_PERIOD_SECONDS (1);
  return Private->Host->Command (Private->Host, &Packet);
}

EFI_STATUS
SetBus (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private,
  IN UINT32                    ClockHz,
  IN UINT8                     BusWidth,
  IN SD_MMC_HOST_TIMING        Timing
  )
{
  EFI_STATUS  Status;

  if ((Private->Host->Capability.MaxClockHz != 0) && (ClockHz > Private->Host->Capability.MaxClockHz)) {
    ClockHz = Private->Host->Capability.MaxClockHz;
  }

  Status = Private->Host->SetBus (Private->Host, ClockHz, BusWidth, Timing);
  if (!EFI_ERROR (Status)) {
    Private->ClockHz  = ClockHz;
    Private->BusWidth = BusWidth;
    Private->Timing   = Timing;
  }

  return Status;
}

//
// EFI_SD_MMC_PASS_THRU_PROTOCOL (one slot, number 0).
//
STATIC
EFI_STATUS
EFIAPI
PassThruPassThru (
  IN     EFI_SD_MMC_PASS_THRU_PROTOCOL        *This,
  IN     UINT8                                Slot,
  IN OUT EFI_SD_MMC_PASS_THRU_COMMAND_PACKET  *Packet,
  IN     EFI_EVENT                            Event OPTIONAL
  )
{
  SD_MMC_PASS_THRU_PRIVATE  *Private;
  EFI_STATUS                Status;
  EFI_TPL                   OldTpl;

  if ((This == NULL) || (Packet == NULL) || (Packet->SdMmcCmdBlk == NULL) || (Packet->SdMmcStatusBlk == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Private = PRIVATE_FROM_PASS_THRU (This);
  if (Slot != 0) {
    return EFI_INVALID_PARAMETER;
  }

  if (Private->CardType == CardTypeNone) {
    return EFI_NO_MEDIA;
  }

  //
  // Blocking only: an asynchronous request is completed before returning
  // and its event signalled. At TPL_CALLBACK, so that the card detect poll
  // cannot run in the middle of it.
  //
  OldTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->RestoreTPL (OldTpl);
  if (OldTpl < TPL_CALLBACK) {
    gBS->RaiseTPL (TPL_CALLBACK);
  }

  Status                    = Private->Host->Command (Private->Host, Packet);
  Packet->TransactionStatus = Status;
  if (OldTpl < TPL_CALLBACK) {
    gBS->RestoreTPL (OldTpl);
  }

  if (Event != NULL) {
    gBS->SignalEvent (Event);
    return EFI_SUCCESS;
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
PassThruGetNextSlot (
  IN     EFI_SD_MMC_PASS_THRU_PROTOCOL  *This,
  IN OUT UINT8                          *Slot
  )
{
  SD_MMC_PASS_THRU_PRIVATE  *Private;

  if ((This == NULL) || (Slot == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Private = PRIVATE_FROM_PASS_THRU (This);
  if ((*Slot == 0xFF) && (Private->CardType != CardTypeNone)) {
    *Slot = 0;
    return EFI_SUCCESS;
  }

  if ((*Slot == 0) || (*Slot == 0xFF)) {
    return EFI_NOT_FOUND;
  }

  return EFI_INVALID_PARAMETER;
}

STATIC
EFI_STATUS
EFIAPI
PassThruBuildDevicePath (
  IN     EFI_SD_MMC_PASS_THRU_PROTOCOL  *This,
  IN     UINT8                          Slot,
  IN OUT EFI_DEVICE_PATH_PROTOCOL       **DevicePath
  )
{
  SD_MMC_PASS_THRU_PRIVATE  *Private;
  SD_DEVICE_PATH            *Node;

  if ((This == NULL) || (DevicePath == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Private = PRIVATE_FROM_PASS_THRU (This);
  if ((Slot != 0) || (Private->CardType == CardTypeNone)) {
    return EFI_NOT_FOUND;
  }

  // SD_DEVICE_PATH and EMMC_DEVICE_PATH have the same layout.
  Node = (SD_DEVICE_PATH *)CreateDeviceNode (
                             MESSAGING_DEVICE_PATH,
                             (Private->CardType == CardTypeSd) ? MSG_SD_DP : MSG_EMMC_DP,
                             sizeof (SD_DEVICE_PATH)
                             );
  if (Node == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Node->SlotNumber = Slot;
  *DevicePath      = (EFI_DEVICE_PATH_PROTOCOL *)Node;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PassThruGetSlotNumber (
  IN  EFI_SD_MMC_PASS_THRU_PROTOCOL  *This,
  IN  EFI_DEVICE_PATH_PROTOCOL       *DevicePath,
  OUT UINT8                          *Slot
  )
{
  SD_MMC_PASS_THRU_PRIVATE  *Private;

  if ((This == NULL) || (DevicePath == NULL) || (Slot == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Private = PRIVATE_FROM_PASS_THRU (This);
  if ((DevicePathType (DevicePath) != MESSAGING_DEVICE_PATH) ||
      ((DevicePathSubType (DevicePath) != MSG_SD_DP) && (DevicePathSubType (DevicePath) != MSG_EMMC_DP)) ||
      (DevicePathNodeLength (DevicePath) != sizeof (SD_DEVICE_PATH)))
  {
    return EFI_UNSUPPORTED;
  }

  if ((((SD_DEVICE_PATH *)DevicePath)->SlotNumber != 0) || (Private->CardType == CardTypeNone)) {
    return EFI_NOT_FOUND;
  }

  *Slot = 0;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PassThruResetDevice (
  IN EFI_SD_MMC_PASS_THRU_PROTOCOL  *This,
  IN UINT8                          Slot
  )
{
  if ((This == NULL) || (Slot != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

/**
  Identify the card in the slot (SD first, then eMMC) and bring the bus up.
  CardType stays CardTypeNone when nothing usable answers.
**/
STATIC
VOID
CardBringUp (
  IN SD_MMC_PASS_THRU_PRIVATE  *Private
  )
{
  SD_MMC_HOST_PROTOCOL  *Host;
  EFI_STATUS            Status;

  Host              = Private->Host;
  Private->CardType = CardTypeNone;
  Status            = EFI_NOT_FOUND;
  if (!Host->Capability.NoSd) {
    Status = SdCardInit (Private);
    if (!EFI_ERROR (Status)) {
      Private->CardType = CardTypeSd;
    }
  }

  if ((Status == EFI_NOT_FOUND) && !Host->Capability.NoMmc) {
    Status = EmmcInit (Private);
    if (!EFI_ERROR (Status)) {
      Private->CardType = CardTypeEmmc;
    }
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "SdMmcPassThru: card bring-up failed: %r\n", Status));
    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "SdMmcPassThru: %a, %a, %u-bit, %u Hz\n",
    (Private->CardType == CardTypeSd) ? "SD card" : "eMMC",
    TimingName (Private->Timing),
    Private->BusWidth,
    Private->ClockHz
    ));
}

/**
  Card detect poll (removable slots). A change that holds for two polls is
  acted on: the card is brought up or dropped, and the pass-thru protocol
  reinstalled so that SdDxe / EmmcDxe rebind (as SdMmcPciHcDxe does).
  Runs at TPL_CALLBACK, the TPL pass-thru commands run at.
**/
STATIC
VOID
EFIAPI
PollCard (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SD_MMC_PASS_THRU_PRIVATE  *Private;
  BOOLEAN                   Present;

  Private = Context;
  Present = Private->Present;
  if (EFI_ERROR (Private->Host->CardPresent (Private->Host, &Present)) || (Present == Private->Present)) {
    Private->Debounce = 0;
    return;
  }

  if (++Private->Debounce < 2) {
    return;
  }

  Private->Debounce = 0;
  Private->Present  = Present;
  if (Present) {
    DEBUG ((DEBUG_INFO, "SdMmcPassThru: card inserted\n"));
    CardBringUp (Private);
  } else {
    DEBUG ((DEBUG_INFO, "SdMmcPassThru: card removed\n"));
    Private->CardType = CardTypeNone;
    Private->Host->Reset (Private->Host, TRUE);   // slot unpowered state, IO back at 3.3 V
  }

  gBS->ReinstallProtocolInterface (
         Private->Controller,
         &gEfiSdMmcPassThruProtocolGuid,
         &Private->PassThru,
         &Private->PassThru
         );
}

//
// Driver binding.
//
STATIC
EFI_STATUS
EFIAPI
BindingSupported (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath
  )
{
  SD_MMC_HOST_PROTOCOL  *Host;
  EFI_STATUS            Status;

  Status = gBS->OpenProtocol (
                  Controller,
                  &gSdMmcHostProtocolGuid,
                  (VOID **)&Host,
                  This->DriverBindingHandle,
                  Controller,
                  EFI_OPEN_PROTOCOL_BY_DRIVER
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  gBS->CloseProtocol (Controller, &gSdMmcHostProtocolGuid, This->DriverBindingHandle, Controller);
  return (Host->Revision >= SD_MMC_HOST_PROTOCOL_REVISION) ? EFI_SUCCESS : EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
EFIAPI
BindingStart (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath
  )
{
  SD_MMC_PASS_THRU_PRIVATE  *Private;
  SD_MMC_HOST_PROTOCOL      *Host;
  BOOLEAN                   Present;
  EFI_STATUS                Status;

  Status = gBS->OpenProtocol (
                  Controller,
                  &gSdMmcHostProtocolGuid,
                  (VOID **)&Host,
                  This->DriverBindingHandle,
                  Controller,
                  EFI_OPEN_PROTOCOL_BY_DRIVER
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Private = AllocateZeroPool (sizeof (*Private));
  if (Private == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto CloseHost;
  }

  Private->Signature                = SD_MMC_PASS_THRU_SIGNATURE;
  Private->Controller               = Controller;
  Private->Host                     = Host;
  Private->PassThru.IoAlign         = sizeof (UINT32);
  Private->PassThru.PassThru        = PassThruPassThru;
  Private->PassThru.GetNextSlot     = PassThruGetNextSlot;
  Private->PassThru.BuildDevicePath = PassThruBuildDevicePath;
  Private->PassThru.GetSlotNumber   = PassThruGetSlotNumber;
  Private->PassThru.ResetDevice     = PassThruResetDevice;

  Present = TRUE;
  Host->CardPresent (Host, &Present);
  Private->Present = Present;
  if (Present) {
    CardBringUp (Private);
  }

  //
  // Installed even without a usable card: SdDxe / EmmcDxe find no slot.
  //
  Status = gBS->InstallProtocolInterface (
                  &Controller,
                  &gEfiSdMmcPassThruProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &Private->PassThru
                  );
  if (!EFI_ERROR (Status)) {
    if (!Host->Capability.NonRemovable) {
      Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollCard, Private, &Private->PollEvent);
      if (!EFI_ERROR (Status)) {
        gBS->SetTimer (Private->PollEvent, TimerPeriodic, CARD_POLL_PERIOD);
      }
    }

    return EFI_SUCCESS;
  }

  FreePool (Private);
CloseHost:
  gBS->CloseProtocol (Controller, &gSdMmcHostProtocolGuid, This->DriverBindingHandle, Controller);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
BindingStop (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN UINTN                        NumberOfChildren,
  IN EFI_HANDLE                   *ChildHandleBuffer
  )
{
  EFI_SD_MMC_PASS_THRU_PROTOCOL  *PassThru;
  SD_MMC_PASS_THRU_PRIVATE       *Private;
  EFI_STATUS                     Status;

  Status = gBS->OpenProtocol (
                  Controller,
                  &gEfiSdMmcPassThruProtocolGuid,
                  (VOID **)&PassThru,
                  This->DriverBindingHandle,
                  Controller,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Private = PRIVATE_FROM_PASS_THRU (PassThru);
  Status  = gBS->UninstallProtocolInterface (Controller, &gEfiSdMmcPassThruProtocolGuid, &Private->PassThru);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Private->PollEvent != NULL) {
    gBS->CloseEvent (Private->PollEvent);
  }

  gBS->CloseProtocol (Controller, &gSdMmcHostProtocolGuid, This->DriverBindingHandle, Controller);
  FreePool (Private);
  return EFI_SUCCESS;
}

STATIC EFI_DRIVER_BINDING_PROTOCOL  mBinding = {
  BindingSupported,
  BindingStart,
  BindingStop,
  0x10,
  NULL,
  NULL
};

EFI_STATUS
EFIAPI
SdMmcPassThruDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  return EfiLibInstallDriverBinding (ImageHandle, SystemTable, &mBinding, ImageHandle);
}
