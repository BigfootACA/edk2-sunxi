/** @file
  USB storage device: USB_STORAGE_DEVICE_PROTOCOL, descriptors, control
  requests and pipes. One device at a time, driven by Poll. Data phases
  use two buffers so BlockIo overlaps the USB transfer; READs are read
  ahead. SET_INTERFACE picks BOT (0) or UAS (1); a bus reset returns to 0.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "UsbStorageDeviceDxe.h"

STATIC USB_STORAGE_DEVICE  mDevice;

//
// Pipe -> endpoint
//
STATIC CONST UINT8  mPipeEndpoint[PipeCount] = {
  STORAGE_DATA_EP, STORAGE_DATA_EP, STORAGE_UAS_EP, STORAGE_UAS_EP
};

STATIC CONST EFI_USBFN_ENDPOINT_DIRECTION  mPipeDirection[PipeCount] = {
  EfiUsbEndpointDirectionDeviceTx, EfiUsbEndpointDirectionDeviceRx,
  EfiUsbEndpointDirectionDeviceTx, EfiUsbEndpointDirectionDeviceRx
};

STATIC CONST CHAR8  *mPipeName[PipeCount] = {
  "data-in", "data-out", "status", "command"
};

EFI_STATUS
StorageSubmit (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_PIPE        Pipe,
  IN VOID                *Buffer,
  IN UINTN               Length
  )
{
  STORAGE_XFER  *Xfer;
  UINTN         Size;
  EFI_STATUS    Status;

  Xfer        = &Dev->Xfer[Pipe];
  Xfer->Done  = FALSE;
  Xfer->Bytes = 0;
  Size        = Length;
  if ((Dev->StreamCount != 0) && (Pipe != PipeCommand)) {
    //
    // UAS with streams: the status and data of a command go on the
    // stream of its tag (UAS 4.3).
    //
    Status = Dev->Streams->Transfer (Dev->Streams, mPipeEndpoint[Pipe], mPipeDirection[Pipe], SwapBytes16 (Dev->UasTag), &Size, Buffer);
  } else {
    Status = Dev->UsbFn->Transfer (Dev->UsbFn, mPipeEndpoint[Pipe], mPipeDirection[Pipe], &Size, Buffer);
  }
  if (!EFI_ERROR (Status)) {
    Xfer->Pending = TRUE;
  } else {
    DEBUG ((DEBUG_ERROR, "UsbStorage: %a transfer of %u bytes: %r\n", mPipeName[Pipe], Length, Status));
  }

  return Status;
}

VOID
StorageStall (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_PIPE        Pipe
  )
{
  BOOLEAN  State;

  State = TRUE;
  Dev->UsbFn->SetEndpointStallState (Dev->UsbFn, mPipeEndpoint[Pipe], mPipeDirection[Pipe], &State);
}

VOID
StorageAbort (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_PIPE        Pipe
  )
{
  Dev->UsbFn->AbortTransfer (Dev->UsbFn, mPipeEndpoint[Pipe], mPipeDirection[Pipe]);
  Dev->Xfer[Pipe].Pending = FALSE;
  Dev->Xfer[Pipe].Done    = FALSE;
}

VOID
StorageAbandon (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  STORAGE_PIPE  Pipe;

  Dev->ResetCount++;
  for (Pipe = 0; Pipe < PipeCount; Pipe++) {
    Dev->Xfer[Pipe].Done = FALSE;
  }
}

/**
  Abort every pipe (the controller may already have: then nothing
  happens) and forget the transfers.
**/
STATIC
VOID
AbortAll (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  STORAGE_PIPE  Pipe;

  for (Pipe = 0; Pipe < PipeCount; Pipe++) {
    if (Dev->Xfer[Pipe].Pending) {
      StorageAbort (Dev, Pipe);
    }
  }

  StorageAbandon (Dev);
  Dev->CommandArmed = FALSE;
}

EFI_STATUS
TransportDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  )
{
  return (Dev->Transport == UsbStorageTransportUas) ? UasDataBegin (Dev, Command, DataIn, Total) :
         BotDataBegin (Dev, Command, DataIn, Total);
}

//
// Control endpoint
//

/**
  @return Length of string descriptor Index in Dev->Ep0, 0 if none.
**/
STATIC
UINTN
StringDescriptor (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT8               Index
  )
{
  CONST CHAR16  *String;
  UINTN         Length;

  switch (Index) {
    case 0:
      Dev->Ep0[0] = 4;
      Dev->Ep0[1] = USB_DESC_TYPE_STRING;
      Dev->Ep0[2] = 0x09;                        // LANGID 0x0409, English (US)
      Dev->Ep0[3] = 0x04;
      return 4;
    case 1:
      String = STORAGE_MANUFACTURER;
      break;
    case 2:
      String = STORAGE_PRODUCT;
      break;
    case 3:
      String = Dev->Serial;
      break;
    default:
      return 0;
  }

  Length = MIN (StrLen (String) * sizeof (CHAR16), sizeof (Dev->Ep0) - 2);
  Length = MIN (Length, 252);
  CopyMem (&Dev->Ep0[2], String, Length);
  Dev->Ep0[0] = (UINT8)(Length + 2);
  Dev->Ep0[1] = USB_DESC_TYPE_STRING;
  return Length + 2;
}

STATIC
VOID
Ep0Answer (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Length
  )
{
  UINTN  Size;

  Size = Length;
  Dev->UsbFn->Transfer (Dev->UsbFn, 0, EfiUsbEndpointDirectionDeviceTx, &Size, Dev->Ep0);
}

STATIC
VOID
Ep0Refuse (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  BOOLEAN  State;

  State = TRUE;
  Dev->UsbFn->SetEndpointStallState (Dev->UsbFn, 0, EfiUsbEndpointDirectionDeviceTx, &State);
}

/**
  Control requests the controller driver hands over: SET_INTERFACE (done
  by the controller already), BOT class requests, string descriptors.
**/
STATIC
VOID
SetupPacket (
  IN USB_STORAGE_DEVICE      *Dev,
  IN EFI_USB_DEVICE_REQUEST  *Request
  )
{
  UINTN  Length;

  if ((Request->RequestType == USB_TARGET_INTERFACE) && (Request->Request == USB_REQ_SET_INTERFACE) &&
      (Request->Index == 0))
  {
    //
    // The endpoints of the old setting are reset: start over on the new one.
    //
    AbortAll (Dev);
    Dev->ResetRecovery = FALSE;
    Dev->Transport     = (Request->Value == STORAGE_ALT_UAS) ? UsbStorageTransportUas : UsbStorageTransportBot;
    Dev->StreamCount   = 0;
    if ((Dev->Transport == UsbStorageTransportUas) && (Dev->Streams != NULL)) {
      Dev->Streams->GetStreams (Dev->Streams, STORAGE_DATA_EP, EfiUsbEndpointDirectionDeviceTx, &Dev->StreamCount);
    }

    ScsiSetSense (Dev, EFI_SCSI_SK_NO_SENSE, 0, 0);
    DEBUG ((DEBUG_INFO, "UsbStorage: %a, %u streams\n", (Dev->Transport == UsbStorageTransportUas) ? "USB Attached SCSI" : "Bulk-Only Transport", Dev->StreamCount));
    Ep0Answer (Dev, 0);
    return;
  }

  if ((Request->RequestType == (USB_ENDPOINT_DIR_IN | USB_REQ_TYPE_CLASS | USB_TARGET_INTERFACE)) &&
      (Request->Request == BOT_REQ_GET_MAX_LUN) && (Request->Value == 0) && (Request->Length >= 1))
  {
    Dev->Ep0[0] = (UINT8)(Dev->LunCount - 1);    // highest LUN
    Ep0Answer (Dev, 1);
    return;
  }

  if ((Request->RequestType == (USB_REQ_TYPE_CLASS | USB_TARGET_INTERFACE)) &&
      (Request->Request == BOT_REQ_RESET) && (Request->Value == 0) && (Request->Length == 0))
  {
    //
    // Bulk-Only Mass Storage Reset: ready for a CBW again; the halts stay
    // until the host clears them (BOT 5.3.4).
    //
    DEBUG ((DEBUG_INFO, "UsbStorage: BOT reset\n"));
    AbortAll (Dev);
    Dev->ResetRecovery = FALSE;
    Ep0Answer (Dev, 0);
    return;
  }

  if ((Request->RequestType == USB_ENDPOINT_DIR_IN) && (Request->Request == USB_REQ_GET_DESCRIPTOR) &&
      ((Request->Value >> 8) == USB_DESC_TYPE_STRING))
  {
    Length = StringDescriptor (Dev, (UINT8)Request->Value);
    if (Length != 0) {
      Ep0Answer (Dev, MIN (Length, Request->Length));
      return;
    }
  }

  Ep0Refuse (Dev);
}

/**
  Take one message from the controller.

  @retval TRUE   A message was handled.
  @retval FALSE  None waiting.
**/
STATIC
BOOLEAN
Pump (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  EFI_USBFN_MESSAGE          Message;
  EFI_USBFN_MESSAGE_PAYLOAD  Payload;
  UINTN                      Size;
  STORAGE_XFER               *Xfer;
  STORAGE_PIPE               Pipe;
  EFI_STATUS                 Status;

  Size   = sizeof (Payload);
  Status = Dev->UsbFn->EventHandler (Dev->UsbFn, &Message, &Size, &Payload);
  if (EFI_ERROR (Status) || (Message == EfiUsbMsgNone)) {
    return FALSE;
  }

  switch (Message) {
    case EfiUsbMsgSetupPacket:
      SetupPacket (Dev, &Payload.udr);
      break;

    case EfiUsbMsgEndpointStatusChangedRx:
    case EfiUsbMsgEndpointStatusChangedTx:
      for (Pipe = 0; Pipe < PipeCount; Pipe++) {
        if ((Payload.utr.EndpointIndex == mPipeEndpoint[Pipe]) && (Payload.utr.Direction == mPipeDirection[Pipe])) {
          break;
        }
      }

      if (Pipe == PipeCount) {
        break;                                   // endpoint 0
      }

      Xfer = &Dev->Xfer[Pipe];
      if (Xfer->Pending) {
        Xfer->Pending = FALSE;
        Xfer->Done    = TRUE;
        Xfer->Status  = Payload.utr.TransferStatus;
        Xfer->Bytes   = Payload.utr.BytesTransferred;
      }

      break;

    case EfiUsbMsgBusEventReset:
      Dev->Status.Attached  = TRUE;
      Dev->Status.Transport = UsbStorageTransportNone;
      Dev->Transport        = UsbStorageTransportBot;
      Dev->ResetRecovery    = FALSE;
      Dev->StreamCount      = 0;
      Dev->CommandArmed     = FALSE;
      StorageAbandon (Dev);
      break;

    case EfiUsbMsgBusEventDetach:
      DEBUG ((DEBUG_INFO, "UsbStorage: detached\n"));
      Dev->StreamCount      = 0;
      Dev->Status.Attached  = FALSE;
      Dev->Status.Transport = UsbStorageTransportNone;
      Dev->CommandArmed     = FALSE;
      StorageAbandon (Dev);
      break;

    case EfiUsbMsgBusEventSpeed:
      Dev->Status.Speed = Payload.ubs;
      DEBUG ((DEBUG_INFO, "UsbStorage: host connected, speed %u\n", Payload.ubs));
      break;

    default:
      break;
  }

  return TRUE;
}

EFI_STATUS
StorageWait (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_PIPE        Pipe,
  IN  UINT32              ResetCount,
  OUT UINTN               *Bytes OPTIONAL
  )
{
  STORAGE_XFER  *Xfer;

  Xfer = &Dev->Xfer[Pipe];
  Dev->UsbWaits++;
  Dev->UsbTicks -= GetPerformanceCounter ();
  gBS->SetTimer (Dev->Timer, TimerRelative, STORAGE_TIMEOUT);
  while (Xfer->Pending && (Dev->ResetCount == ResetCount)) {
    if (!Pump (Dev) && (gBS->CheckEvent (Dev->Timer) == EFI_SUCCESS)) {
      DEBUG ((DEBUG_ERROR, "UsbStorage: %a transfer timeout\n", mPipeName[Pipe]));
      StorageAbort (Dev, Pipe);
      StorageAbandon (Dev);
      break;
    }

    if (Dev->ReadyNext && Dev->Xfer[PipeCommand].Done) {
      Dev->ReadyNext = FALSE;
      UasReadyNext (Dev);                        // waits on the status pipe: uses the timer
      gBS->SetTimer (Dev->Timer, TimerRelative, STORAGE_TIMEOUT);
    }
  }

  gBS->SetTimer (Dev->Timer, TimerCancel, 0);
  Dev->UsbTicks += GetPerformanceCounter ();
  if ((Dev->ResetCount != ResetCount) || !Xfer->Done || (Xfer->Status != UsbTransferStatusComplete)) {
    return EFI_ABORTED;
  }

  Xfer->Done = FALSE;
  if (Bytes != NULL) {
    *Bytes = Xfer->Bytes;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
StorageSend (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_PIPE        Pipe,
  IN  VOID                *Buffer,
  IN  UINTN               Length,
  IN  UINT32              ResetCount
  )
{
  EFI_STATUS  Status;

  Status = StorageSubmit (Dev, Pipe, Buffer, Length);
  if (!EFI_ERROR (Status)) {
    Status = StorageWait (Dev, Pipe, ResetCount, NULL);
  }

  return Status;
}

//
// USB_STORAGE_DEVICE_PROTOCOL
//
STATIC
VOID
InitEndpoint (
  OUT USB_ENDPOINT_DESCRIPTOR  *Endpoint,
  IN  UINT8                    Address,
  IN  UINT8                    Length
  )
{
  Endpoint->Length          = Length;            // > 7: class descriptor follows
  Endpoint->DescriptorType  = USB_DESC_TYPE_ENDPOINT;
  Endpoint->EndpointAddress = Address;
  Endpoint->Attributes      = USB_ENDPOINT_BULK;
  Endpoint->MaxPacketSize   = 512;               // the controller driver sets it
  Endpoint->Interval        = 0;
}

STATIC
VOID
InitInterface (
  OUT USB_INTERFACE_DESCRIPTOR  *Interface,
  IN  UINT8                     AltSetting,
  IN  UINT8                     Endpoints,
  IN  UINT8                     Protocol
  )
{
  Interface->Length            = sizeof (USB_INTERFACE_DESCRIPTOR);
  Interface->DescriptorType    = USB_DESC_TYPE_INTERFACE;
  Interface->InterfaceNumber   = 0;
  Interface->AlternateSetting  = AltSetting;
  Interface->NumEndpoints      = Endpoints;
  Interface->InterfaceClass    = 0x08;           // mass storage
  Interface->InterfaceSubClass = 0x06;           // SCSI transparent command set
  Interface->InterfaceProtocol = Protocol;
  Interface->Interface         = 0;
}

STATIC
VOID
BuildDescriptors (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  USB_DEVICE_DESCRIPTOR  *Device;
  USB_CONFIG_DESCRIPTOR  *Config;
  UINTN                  Index;

  STATIC CONST UINT8  UasAddress[4] = {
    STORAGE_UAS_EP, USB_ENDPOINT_DIR_IN | STORAGE_UAS_EP, USB_ENDPOINT_DIR_IN | STORAGE_DATA_EP, STORAGE_DATA_EP
  };
  STATIC CONST UINT8  UasPipeId[4] = {
    UAS_PIPE_ID_COMMAND, UAS_PIPE_ID_STATUS, UAS_PIPE_ID_DATA_IN, UAS_PIPE_ID_DATA_OUT
  };

  Device                    = &Dev->DeviceDescriptor;
  Device->Length            = sizeof (USB_DEVICE_DESCRIPTOR);
  Device->DescriptorType    = USB_DESC_TYPE_DEVICE;
  Device->BcdUSB            = 0x0200;
  Device->DeviceClass       = 0;                 // per interface
  Device->DeviceSubClass    = 0;
  Device->DeviceProtocol    = 0;
  Device->MaxPacketSize0    = 64;
  Device->IdVendor          = STORAGE_VENDOR_ID;
  Device->IdProduct         = STORAGE_PRODUCT_ID;
  Device->BcdDevice         = 0x0100;
  Device->StrManufacturer   = 1;
  Device->StrProduct        = 2;
  Device->StrSerialNumber   = 3;
  Device->NumConfigurations = 1;

  //
  // NumInterfaces: entries of InterfaceInfoTable, alternate settings
  // included (UsbFnIo controller drivers of this tree count interfaces
  // for the host themselves); TotalLength is theirs to compute.
  //
  Config                     = &Dev->ConfigDescriptor;
  Config->Length             = sizeof (USB_CONFIG_DESCRIPTOR);
  Config->DescriptorType     = USB_DESC_TYPE_CONFIG;
  Config->TotalLength        = 0;
  Config->NumInterfaces      = Dev->UasOffered ? 2 : 1;
  Config->ConfigurationValue = 1;
  Config->Configuration      = 0;
  Config->Attributes         = 0xC0;             // self powered
  Config->MaxPower           = 50;               // 100 mA

  InitInterface (&Dev->BotInterface, STORAGE_ALT_BOT, 2, 0x50);
  InitEndpoint (&Dev->BotEndpoints[0], USB_ENDPOINT_DIR_IN | STORAGE_DATA_EP, sizeof (USB_ENDPOINT_DESCRIPTOR));
  InitEndpoint (&Dev->BotEndpoints[1], STORAGE_DATA_EP, sizeof (USB_ENDPOINT_DESCRIPTOR));
  Dev->BotEndpointTable[0] = &Dev->BotEndpoints[0];
  Dev->BotEndpointTable[1] = &Dev->BotEndpoints[1];

  InitInterface (&Dev->UasInterface, STORAGE_ALT_UAS, 4, 0x62);
  for (Index = 0; Index < 4; Index++) {
    InitEndpoint (&Dev->UasEndpoints[Index].Endpoint, UasAddress[Index], sizeof (UAS_ENDPOINT_DESCRIPTORS));
    Dev->UasEndpoints[Index].PipeUsage.Length         = sizeof (UAS_PIPE_USAGE_DESCRIPTOR);
    Dev->UasEndpoints[Index].PipeUsage.DescriptorType = UAS_DESC_PIPE_USAGE;
    Dev->UasEndpoints[Index].PipeUsage.PipeId         = UasPipeId[Index];
    Dev->UasEndpoints[Index].PipeUsage.Reserved       = 0;
    Dev->UasEndpointTable[Index]                      = &Dev->UasEndpoints[Index].Endpoint;
  }

  Dev->InterfaceInfo[0].InterfaceDescriptor     = &Dev->BotInterface;
  Dev->InterfaceInfo[0].EndpointDescriptorTable = Dev->BotEndpointTable;
  Dev->InterfaceInfo[1].InterfaceDescriptor     = &Dev->UasInterface;
  Dev->InterfaceInfo[1].EndpointDescriptorTable = Dev->UasEndpointTable;
  Dev->InterfaceTable[0]                        = &Dev->InterfaceInfo[0];
  Dev->InterfaceTable[1]                        = &Dev->InterfaceInfo[1];
  Dev->ConfigInfo.ConfigDescriptor              = &Dev->ConfigDescriptor;
  Dev->ConfigInfo.InterfaceInfoTable            = Dev->InterfaceTable;
  Dev->ConfigTable[0]                           = &Dev->ConfigInfo;
  Dev->DeviceInfo.DeviceDescriptor              = &Dev->DeviceDescriptor;
  Dev->DeviceInfo.ConfigInfoTable               = Dev->ConfigTable;
}

STATIC
VOID
FreeBuffer (
  IN     USB_STORAGE_DEVICE  *Dev,
  IN OUT UINT8               **Buffer
  )
{
  if (*Buffer != NULL) {
    Dev->UsbFn->FreeTransferBuffer (Dev->UsbFn, *Buffer);
    *Buffer = NULL;
  }
}

STATIC
VOID
FreeBuffers (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  FreeBuffer (Dev, &Dev->Command);
  FreeBuffer (Dev, &Dev->StatusIu);
  FreeBuffer (Dev, &Dev->Small);
  FreeBuffer (Dev, &Dev->Data[0]);
  FreeBuffer (Dev, &Dev->Data[1]);
}

STATIC
EFI_STATUS
AllocateBuffers (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  EFI_USBFN_IO_PROTOCOL  *UsbFn;
  EFI_STATUS             Status;

  UsbFn  = Dev->UsbFn;
  Status = UsbFn->AllocateTransferBuffer (UsbFn, STORAGE_COMMAND_BUFFER, (VOID **)&Dev->Command);
  if (!EFI_ERROR (Status)) {
    Status = UsbFn->AllocateTransferBuffer (UsbFn, STORAGE_STATUS_BUFFER, (VOID **)&Dev->StatusIu);
  }

  if (!EFI_ERROR (Status)) {
    Status = UsbFn->AllocateTransferBuffer (UsbFn, STORAGE_SMALL_BUFFER, (VOID **)&Dev->Small);
  }

  if (!EFI_ERROR (Status)) {
    Status = UsbFn->AllocateTransferBuffer (UsbFn, Dev->DataSize, (VOID **)&Dev->Data[0]);
  }

  if (!EFI_ERROR (Status)) {
    Status = UsbFn->AllocateTransferBuffer (UsbFn, Dev->DataSize, (VOID **)&Dev->Data[1]);
  }

  return Status;
}

/**
  Take Lun's medium from its consumers (DiskIo, partitions, file systems),
  which would cache what the host is rewriting. Its producer is left
  alone, so the EFI_BLOCK_IO_PROTOCOL stays valid until ReleaseMedia.
**/
STATIC
EFI_STATUS
TakeMedium (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_LUN         *Lun,
  IN EFI_HANDLE          MediaHandle
  )
{
  EFI_STATUS  Status;
  UINT32      BlockSize;

  Status = gBS->OpenProtocol (
                  MediaHandle,
                  &gEfiBlockIoProtocolGuid,
                  (VOID **)&Lun->BlockIo,
                  Dev->ImageHandle,
                  MediaHandle,
                  EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_EXCLUSIVE
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: open medium: %r\n", Status));
    Lun->BlockIo = NULL;
    return Status;
  }

  Lun->MediaHandle = MediaHandle;
  if (EFI_ERROR (gBS->HandleProtocol (MediaHandle, &gEfiBlockIo2ProtocolGuid, (VOID **)&Lun->BlockIo2))) {
    Lun->BlockIo2 = NULL;
  }

  BlockSize = Lun->BlockIo->Media->BlockSize;
  if (!Lun->BlockIo->Media->MediaPresent) {
    return EFI_NO_MEDIA;
  }

  if ((BlockSize < 512) || ((BlockSize % 512) != 0) || ((BlockSize & (BlockSize - 1)) != 0)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: block size %u not supported\n", BlockSize));
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

/**
  Give the media back and reconnect their consumers (which re-read the
  partition tables the host may have changed).
**/
STATIC
VOID
ReleaseMedia (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  UINTN        Index;
  STORAGE_LUN  *Lun;

  PrefetchDrop (Dev);                            // waits for a background read
  for (Index = 0; Index < Dev->LunCount; Index++) {
    Lun = &Dev->Luns[Index];
    if (Lun->MediaHandle != NULL) {
      gBS->CloseProtocol (Lun->MediaHandle, &gEfiBlockIoProtocolGuid, Dev->ImageHandle, Lun->MediaHandle);
      gBS->ConnectController (Lun->MediaHandle, NULL, NULL, TRUE);
    }
  }

  ZeroMem (Dev->Luns, sizeof (Dev->Luns));
  Dev->LunCount    = 0;
  Dev->CurrentLun  = 0;
  Dev->BlockIo     = NULL;
  Dev->MediaHandle = NULL;
  Dev->BlockIo2    = NULL;
  Dev->PassThru    = NULL;
}

/**
  @return The handle with a whole medium (EFI_BLOCK_IO_PROTOCOL with a
          capacity) whose device path is exactly DevicePath, NULL if none.
**/
STATIC
EFI_HANDLE
FindMedium (
  IN EFI_DEVICE_PATH_PROTOCOL  *DevicePath
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Remaining;
  EFI_HANDLE                Handle;
  EFI_BLOCK_IO_PROTOCOL     *BlockIo;

  Remaining = DevicePath;
  if (EFI_ERROR (gBS->LocateDevicePath (&gEfiBlockIoProtocolGuid, &Remaining, &Handle)) || !IsDevicePathEnd (Remaining) ||
      EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)))
  {
    return NULL;
  }

  if (BlockIo->Media->LogicalPartition || !BlockIo->Media->MediaPresent || (BlockIo->Media->LastBlock == 0)) {
    return NULL;                                 // e.g. a UFS well-known LUN: pass-through only
  }

  return Handle;
}

/**
  The units of the SCSI controller on Handle, as LUNs (whole device).
**/
STATIC
EFI_STATUS
AddWholeDevice (
  IN USB_STORAGE_DEVICE  *Dev,
  IN EFI_HANDLE          Handle,
  IN UINT32              Flags
  )
{
  EFI_EXT_SCSI_PASS_THRU_PROTOCOL  *PassThru;
  EFI_DEVICE_PATH_PROTOCOL         *ControllerPath;
  EFI_DEVICE_PATH_PROTOCOL         *Node;
  EFI_DEVICE_PATH_PROTOCOL         *Path;
  UINT8                            Target[TARGET_MAX_BYTES];
  UINT8                            *TargetPointer;
  UINT64                           UnitLun;
  EFI_HANDLE                       MediaHandle;
  STORAGE_LUN                      *Lun;
  EFI_STATUS                       Status;

  Status = gBS->HandleProtocol (Handle, &gEfiExtScsiPassThruProtocolGuid, (VOID **)&PassThru);
  if (EFI_ERROR (Status)) {
    return EFI_INVALID_PARAMETER;
  }

  ControllerPath = DevicePathFromHandle (Handle);
  SetMem (Target, sizeof (Target), 0xFF);
  TargetPointer = Target;
  UnitLun       = 0;
  while (!EFI_ERROR (PassThru->GetNextTargetLun (PassThru, &TargetPointer, &UnitLun))) {
    if (Dev->LunCount == USB_STORAGE_DEVICE_MAX_LUNS) {
      return EFI_BUFFER_TOO_SMALL;
    }

    Lun = &Dev->Luns[Dev->LunCount++];
    ZeroMem (Lun, sizeof (*Lun));
    Lun->PassThru     = PassThru;
    Lun->PassThruLun  = UnitLun;
    Lun->FullPassThru = TRUE;
    Lun->ReadOnly     = (Flags & USB_STORAGE_DEVICE_READ_ONLY) != 0;
    CopyMem (Lun->PassThruTarget, Target, sizeof (Lun->PassThruTarget));

    MediaHandle = NULL;
    if ((ControllerPath != NULL) && !EFI_ERROR (PassThru->BuildDevicePath (PassThru, Target, UnitLun, &Node))) {
      Path = AppendDevicePathNode (ControllerPath, Node);
      FreePool (Node);
      if (Path != NULL) {
        MediaHandle = FindMedium (Path);
        FreePool (Path);
      }
    }

    if (MediaHandle != NULL) {
      Status = TakeMedium (Dev, Lun, MediaHandle);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      Lun->ReadOnly = Lun->ReadOnly || Lun->BlockIo->Media->ReadOnly;
    }

    DEBUG ((DEBUG_INFO, "UsbStorage: LUN %u: unit 0x%lx%a\n", Dev->LunCount - 1, UnitLun, (MediaHandle != NULL) ? " (medium)" : ""));
  }

  return EFI_SUCCESS;
}

/**
  The LUNs of Media (Lun->BlockSize of pass-through only units is read
  later, with the buffers).
**/
STATIC
EFI_STATUS
AddMedia (
  IN USB_STORAGE_DEVICE               *Dev,
  IN UINTN                            MediumCount,
  IN CONST USB_STORAGE_DEVICE_MEDIUM  *Media
  )
{
  UINTN        Index;
  STORAGE_LUN  *Lun;
  EFI_STATUS   Status;

  for (Index = 0; Index < MediumCount; Index++) {
    if (Media[Index].Handle == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if ((Media[Index].Flags & USB_STORAGE_DEVICE_WHOLE_DEVICE) != 0) {
      Status = AddWholeDevice (Dev, Media[Index].Handle, Media[Index].Flags);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      continue;
    }

    if (Dev->LunCount == USB_STORAGE_DEVICE_MAX_LUNS) {
      return EFI_BUFFER_TOO_SMALL;
    }

    Lun = &Dev->Luns[Dev->LunCount++];
    ZeroMem (Lun, sizeof (*Lun));
    Status = TakeMedium (Dev, Lun, Media[Index].Handle);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Lun->ReadOnly = ((Media[Index].Flags & USB_STORAGE_DEVICE_READ_ONLY) != 0) || Lun->BlockIo->Media->ReadOnly;
    if ((Media[Index].Flags & USB_STORAGE_DEVICE_SCSI_PASS_THRU) != 0) {
      PassThruOpen (Lun);
    }
  }

  return (Dev->LunCount == 0) ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

/**
  @return The streams extension of UsbFnIo (installed on its handle by
          controller drivers that have one), NULL if none.
**/
STATIC
USBFN_IO_STREAMS_PROTOCOL *
FindStreams (
  IN EFI_USBFN_IO_PROTOCOL  *UsbFnIo
  )
{
  EFI_HANDLE                 *Handles;
  UINTN                      Count;
  UINTN                      Index;
  USBFN_IO_STREAMS_PROTOCOL  *Streams;
  USBFN_IO_STREAMS_PROTOCOL  *Found;

  Found = NULL;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gUsbFnIoStreamsProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gUsbFnIoStreamsProtocolGuid, (VOID **)&Streams)) &&
        (Streams->Revision >= USBFN_IO_STREAMS_PROTOCOL_REVISION) && (Streams->UsbFnIo == UsbFnIo))
    {
      Found = Streams;
      break;
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC
EFI_STATUS
EFIAPI
StorageStart (
  IN USB_STORAGE_DEVICE_PROTOCOL      *This,
  IN EFI_USBFN_IO_PROTOCOL            *UsbFnIo,
  IN UINTN                            MediumCount,
  IN CONST USB_STORAGE_DEVICE_MEDIUM  *Media,
  IN UINT32                           Flags,
  IN CONST CHAR16                     *SerialNumber OPTIONAL
  )
{
  USB_STORAGE_DEVICE  *Dev;
  EFI_STATUS          Status;
  UINTN               BlockSize;
  UINTN               MaxTransfer;
  UINTN               Index;
  STORAGE_LUN         *Lun;

  if ((This == NULL) || (UsbFnIo == NULL) || (MediumCount == 0) || (Media == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Dev = USB_STORAGE_DEVICE_FROM_THIS (This);
  if (Dev->Started) {
    return EFI_ALREADY_STARTED;
  }

  ZeroMem (Dev->Luns, sizeof (Dev->Luns));
  Dev->LunCount = 0;
  Status        = AddMedia (Dev, MediumCount, Media);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: media: %r\n", Status));
    ReleaseMedia (Dev);
    return Status;
  }

  //
  // Data buffers: whole blocks of every medium, at most one controller
  // transfer each (block sizes are powers of two).
  //
  BlockSize = 512;
  for (Index = 0; Index < Dev->LunCount; Index++) {
    if (Dev->Luns[Index].BlockIo != NULL) {
      BlockSize = MAX (BlockSize, Dev->Luns[Index].BlockIo->Media->BlockSize);
    }
  }

  Dev->UsbFn       = UsbFnIo;
  Dev->Streams     = FindStreams (UsbFnIo);
  Dev->StreamCount = 0;
  Dev->UasOffered  = (Flags & USB_STORAGE_DEVICE_NO_UAS) == 0;
  StrCpyS (Dev->Serial, ARRAY_SIZE (Dev->Serial), L"000000000001");
  if ((SerialNumber != NULL) && (StrLen (SerialNumber) >= 12)) {
    StrnCpyS (Dev->Serial, ARRAY_SIZE (Dev->Serial), SerialNumber, STORAGE_SERIAL_MAX);
  }

  MaxTransfer = SIZE_64KB;
  UsbFnIo->GetMaxTransferSize (UsbFnIo, &MaxTransfer);
  Dev->DataSize = MIN ((UINTN)STORAGE_BUFFER_SIZE, MaxTransfer);
  Dev->DataSize = MAX (Dev->DataSize - Dev->DataSize % BlockSize, BlockSize);

  Status = UsbFnIo->StartController (UsbFnIo);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: StartController: %r\n", Status));
    ReleaseMedia (Dev);
    return Status;
  }

  Status = AllocateBuffers (Dev);
  ZeroMem (Dev->Xfer, sizeof (Dev->Xfer));
  ZeroMem (&Dev->Status, sizeof (Dev->Status));
  Dev->MediaTicks = 0;
  Dev->UsbTicks   = 0;
  Dev->MediaCalls = 0;
  Dev->UsbWaits   = 0;
  PrefetchDrop (Dev);
  Dev->PrefetchHits  = 0;
  Dev->EarlyReady    = FALSE;
  Dev->ReadyNext     = FALSE;
  Dev->Transport     = UsbStorageTransportBot;
  Dev->ResetRecovery = FALSE;
  Dev->CommandArmed  = FALSE;
  for (Index = 0; !EFI_ERROR (Status) && (Index < Dev->LunCount); Index++) {
    Lun = &Dev->Luns[Index];
    if ((Lun->BlockIo == NULL) && (Lun->PassThru != NULL)) {
      Lun->BlockSize = PassThruBlockSize (Dev, Lun);
    }
  }

  Dev->CurrentLun = MAX_UINTN;                   // SelectLun loads LUN 0
  SelectLun (Dev, 0);
  ScsiSetSense (Dev, EFI_SCSI_SK_NO_SENSE, 0, 0);

  BuildDescriptors (Dev);
  if (!EFI_ERROR (Status)) {
    Status = UsbFnIo->ConfigureEnableEndpoints (UsbFnIo, &Dev->DeviceInfo);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: start: %r\n", Status));
    FreeBuffers (Dev);
    UsbFnIo->StopController (UsbFnIo);
    ReleaseMedia (Dev);
    return Status;
  }

  Dev->Started = TRUE;
  DEBUG ((DEBUG_INFO, "UsbStorage: started: %u LUNs, %a, buffers 2 x %u\n", Dev->LunCount,
    Dev->UasOffered ? "BOT + UAS" : "BOT", Dev->DataSize));
  for (Index = 0; Index < Dev->LunCount; Index++) {
    Lun = &Dev->Luns[Index];
    DEBUG ((DEBUG_INFO, "UsbStorage: LUN %u: %a%a, %lu blocks of %u bytes%a\n", Index,
      (Lun->BlockIo != NULL) ? "medium" : "unit",
      Lun->FullPassThru ? " (whole device)" : ((Lun->PassThru != NULL) ? " (pass-through)" : ""),
      (Lun->BlockIo != NULL) ? Lun->BlockIo->Media->LastBlock + 1 : 0,
      (Lun->BlockIo != NULL) ? Lun->BlockIo->Media->BlockSize : Lun->BlockSize,
      Lun->ReadOnly ? ", read-only" : ""));
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
StoragePoll (
  IN  USB_STORAGE_DEVICE_PROTOCOL  *This,
  OUT USB_STORAGE_DEVICE_STATUS    *Status OPTIONAL
  )
{
  USB_STORAGE_DEVICE  *Dev;
  STORAGE_XFER        *Rx;
  UINTN               Count;
  BOOLEAN             Uas;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Dev = USB_STORAGE_DEVICE_FROM_THIS (This);
  if (!Dev->Started) {
    return EFI_NOT_STARTED;
  }

  for (Count = 0; (Count < 16) && Pump (Dev); Count++) {
  }

  Uas = (Dev->Transport == UsbStorageTransportUas);
  Rx  = &Dev->Xfer[Uas ? PipeCommand : PipeDataOut];
  if (Rx->Done && Dev->CommandArmed) {
    Rx->Done          = FALSE;
    Dev->CommandArmed = FALSE;
    if (Rx->Status == UsbTransferStatusComplete) {
      if (Uas) {
        UasCommand (Dev, Rx->Bytes);
      } else {
        BotCommand (Dev, Rx->Bytes);
      }
    }
  }

  if (Dev->Transport == UsbStorageTransportUas) {
    UasArm (Dev);
  } else {
    BotArm (Dev);
  }

  if (Status != NULL) {
    CopyMem (Status, &Dev->Status, sizeof (*Status));
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
StorageStop (
  IN USB_STORAGE_DEVICE_PROTOCOL  *This
  )
{
  USB_STORAGE_DEVICE  *Dev;
  UINTN               Index;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Dev = USB_STORAGE_DEVICE_FROM_THIS (This);
  if (!Dev->Started) {
    return EFI_NOT_STARTED;
  }

  Dev->UsbFn->StopController (Dev->UsbFn);       // aborts what is in flight
  PrefetchDrop (Dev);
  for (Index = 0; Index < Dev->LunCount; Index++) {
    if ((Dev->Luns[Index].BlockIo != NULL) && !Dev->Luns[Index].ReadOnly) {
      Dev->Luns[Index].BlockIo->FlushBlocks (Dev->Luns[Index].BlockIo);
    }
  }

  FreeBuffers (Dev);
  ReleaseMedia (Dev);
  Dev->Started = FALSE;
  DEBUG ((DEBUG_INFO, "UsbStorage: stopped: %u commands, %lu bytes read, %lu written, %u errors\n", Dev->Status.Commands,
    Dev->Status.BytesRead, Dev->Status.BytesWritten, Dev->Status.Errors));
  DEBUG ((DEBUG_INFO, "UsbStorage: medium %lu calls %lu us, USB %lu waits %lu us, %lu read-ahead hits\n", Dev->MediaCalls,
    DivU64x32 (GetTimeInNanoSecond (Dev->MediaTicks), 1000), Dev->UsbWaits, DivU64x32 (GetTimeInNanoSecond (Dev->UsbTicks), 1000),
    Dev->PrefetchHits));
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
UsbStorageDeviceDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  mDevice.Signature         = USB_STORAGE_DEVICE_SIGNATURE;
  mDevice.ImageHandle       = ImageHandle;
  mDevice.Protocol.Revision = USB_STORAGE_DEVICE_PROTOCOL_REVISION;
  mDevice.Protocol.Start    = StorageStart;
  mDevice.Protocol.Poll     = StoragePoll;
  mDevice.Protocol.Stop     = StorageStop;

  Status = gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &mDevice.Timer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (0, 0, NULL, NULL, &mDevice.AheadToken.Event);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return gBS->InstallMultipleProtocolInterfaces (&ImageHandle, &gUsbStorageDeviceProtocolGuid, &mDevice.Protocol, NULL);
}
