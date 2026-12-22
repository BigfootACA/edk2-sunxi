/** @file
  DWC3 peripheral side: EFI_USBFN_IO_PROTOCOL 1.1 plus bulk streams
  (USBFN_IO_STREAMS_PROTOCOL) for UAS.

  One client owns the controller from StartController to StopController;
  Fastboot is refused meanwhile. SuperSpeed descriptors are derived from
  the client's (the 1.1 protocol has none). The driver answers the standard
  control requests itself and passes the rest to the client; an unanswered
  request is accepted without a data stage and stalled with one.
  Alternate settings are separate InterfaceInfoTable entries.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "DwUsb3Dxe.h"

#define EP0_MAX_PACKET  64                        // high / full speed
#define EP_INDEX(Ep)    ((UINT8)((Ep) >> 1))
#define EP_IS_IN(Ep)    (((Ep) & 1) != 0)

#pragma pack (1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  UINT64                      BaseAddress;
  EFI_DEVICE_PATH_PROTOCOL    End;
} DW_USB3_FN_PATH;
#pragma pack ()

STATIC CONST DW_USB3_FN_PATH  mFnPathTemplate = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH) + sizeof (UINT64), 0 }
    },
    { 0 }
  },
  0,
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 }
  }
};

STATIC
UINTN
PhysicalEp (
  IN UINT8                         EndpointIndex,
  IN EFI_USBFN_ENDPOINT_DIRECTION  Direction
  )
{
  return ((UINTN)EndpointIndex << 1) | ((Direction == EfiUsbEndpointDirectionDeviceTx) ? 1 : 0);
}

STATIC
BOOLEAN
QueueMessage (
  IN DW_USB3            *Dwc,
  IN EFI_USBFN_MESSAGE  Message,
  IN CONST VOID         *Payload OPTIONAL,
  IN UINTN              PayloadSize
  )
{
  UINTN           Tail;
  DW_USB3_FN_MSG  *Msg;

  Tail = (Dwc->FnMsgTail + 1) % FN_MSG_QUEUE_SIZE;
  if (Tail == Dwc->FnMsgHead) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: UsbFn message queue full, message %u dropped\n", Message));
    return FALSE;
  }

  Msg = &Dwc->FnMsg[Dwc->FnMsgTail];
  ZeroMem (&Msg->Payload, sizeof (Msg->Payload));
  Msg->Message = Message;
  if (Payload != NULL) {
    CopyMem (&Msg->Payload, Payload, PayloadSize);
  }

  Dwc->FnMsgTail = Tail;
  return TRUE;
}

//
// Bulk endpoints
//

/**
  Hand the queued transfer of Ep to the controller.
**/
STATIC
EFI_STATUS
StartEp (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep
  )
{
  DW_USB3_FN_EP  *FnEp;
  UINT32         Ctrl;
  EFI_STATUS     Status;

  FnEp = &Dwc->FnEp[Ep];
  Ctrl = TRB_CTRL_TRBCTL (TRBCTL_NORMAL);
  if (!EP_IS_IN (Ep)) {
    Ctrl |= TRB_CTRL_ISP_IMI;
  }

  if (FnEp->Streams) {
    Ctrl |= TRB_CTRL_SID (FnEp->StreamId);
  }

  if (EP_IS_IN (Ep) && FnEp->ZeroLength && (FnEp->TrbLength != 0) && ((FnEp->TrbLength % FnEp->MaxPacket) == 0)) {
    FillTrb (&FnEp->Trb[1], FnEp->Device, 0, Ctrl | TRB_CTRL_LST | TRB_CTRL_IOC);
    FillTrb (&FnEp->Trb[0], FnEp->Device, FnEp->TrbLength, Ctrl | TRB_CTRL_CHN);
  } else if (!EP_IS_IN (Ep) && (FnEp->TailLength != 0)) {
    //
    // Whole packets into the client's buffer, the last short one into the
    // bounce buffer (a whole max packet, as the controller writes them).
    //
    FillTrb (&FnEp->Trb[1], FnEp->BounceDevice, FnEp->MaxPacket, Ctrl | TRB_CTRL_LST | TRB_CTRL_IOC);
    FillTrb (&FnEp->Trb[0], FnEp->Device, FnEp->TrbLength, Ctrl | TRB_CTRL_CHN);
  } else {
    FnEp->Trb[1].Ctrl = 0;
    FillTrb (&FnEp->Trb[0], FnEp->Device, FnEp->TrbLength, Ctrl | TRB_CTRL_LST | TRB_CTRL_IOC);
  }

  Status = StartStreamTransfer (Dwc, Ep, FnEp->TrbDevice, FnEp->Streams ? FnEp->StreamId : 0, &FnEp->Resource);
  if (!EFI_ERROR (Status)) {
    FnEp->Started = TRUE;
  }

  return Status;
}

/**
  Finish the queued transfer of Ep: unmap (or copy out of the bounce
  buffer) and, if Notify, report it to the client.
**/
STATIC
VOID
CompleteEp (
  IN DW_USB3                    *Dwc,
  IN UINTN                      Ep,
  IN EFI_USBFN_TRANSFER_STATUS  Status,
  IN UINTN                      Bytes,
  IN BOOLEAN                    Notify
  )
{
  DW_USB3_FN_EP              *FnEp;
  EFI_USBFN_TRANSFER_RESULT  Result;

  FnEp = &Dwc->FnEp[Ep];
  if (!FnEp->Queued) {
    return;
  }

  Bytes = MIN (Bytes, FnEp->Length);
  if (FnEp->UseBounce) {
    if (!EP_IS_IN (Ep) && (Bytes != 0)) {
      CopyMem (FnEp->Buffer, FnEp->Bounce, Bytes);
    }
  } else {
    if (FnEp->Mapping != NULL) {
      DmaUnmap (FnEp->Mapping);
    }

    if (!EP_IS_IN (Ep) && (FnEp->TailLength != 0) && (Bytes > FnEp->TrbLength)) {
      CopyMem ((UINT8 *)FnEp->Buffer + FnEp->TrbLength, FnEp->Bounce, Bytes - FnEp->TrbLength);
    }
  }

  FnEp->TailLength = 0;

  FnEp->Mapping = NULL;
  FnEp->Queued  = FALSE;
  FnEp->Started = FALSE;
  if (Notify) {
    Result.BytesTransferred = Bytes;
    Result.TransferStatus   = Status;
    Result.EndpointIndex    = EP_INDEX (Ep);
    Result.Direction        = EP_IS_IN (Ep) ? EfiUsbEndpointDirectionDeviceTx : EfiUsbEndpointDirectionDeviceRx;
    Result.Buffer           = FnEp->Buffer;
    QueueMessage (
      Dwc,
      EP_IS_IN (Ep) ? EfiUsbMsgEndpointStatusChangedTx : EfiUsbMsgEndpointStatusChangedRx,
      &Result,
      sizeof (Result)
      );
  }
}

STATIC
UINTN
BytesDone (
  IN DW_USB3_FN_EP  *FnEp
  )
{
  UINTN  Bytes;

  Bytes = FnEp->TrbLength - (*(volatile UINT32 *)&FnEp->Trb[0].Size & TRB_SIZE_MASK);
  if ((FnEp->TailLength != 0) && (Bytes == FnEp->TrbLength)) {
    //
    // Trb[0] full: the rest went to the bounce buffer (a short packet in
    // Trb[0] ends the transfer there and Trb[1] stays untouched).
    //
    Bytes += FnEp->MaxPacket - (*(volatile UINT32 *)&FnEp->Trb[1].Size & TRB_SIZE_MASK);
  }

  return Bytes;
}

STATIC
VOID
AbortEp (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN BOOLEAN  Notify
  )
{
  DW_USB3_FN_EP  *FnEp;
  UINTN          Bytes;

  FnEp  = &Dwc->FnEp[Ep];
  Bytes = 0;
  if (FnEp->Started) {
    EndTransfer (Dwc, Ep, FnEp->Resource);
    Bytes = BytesDone (FnEp);
  }

  CompleteEp (Dwc, Ep, UsbTransferStatusAborted, Bytes, Notify);
}

/**
  Stall or un-stall a configured endpoint. A transfer in flight is ended
  first (as Linux dwc3 does before CLEAR_STALL) and stays queued: it
  restarts from its first byte once the endpoint is un-stalled.
**/
STATIC
EFI_STATUS
SetHalt (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN BOOLEAN  Halt
  )
{
  DW_USB3_FN_EP  *FnEp;
  EFI_STATUS     Status;

  FnEp = &Dwc->FnEp[Ep];
  if (FnEp->Started) {
    EndTransfer (Dwc, Ep, FnEp->Resource);
    FnEp->Started = FALSE;
  }

  if (Halt) {
    Status = EpCommand (Dwc, Ep, DEPCMD_SETSTALL, 0, 0, 0, NULL);
    if (!EFI_ERROR (Status)) {
      FnEp->Stalled = TRUE;
    }

    return Status;
  }

  Status        = EpCommand (Dwc, Ep, DEPCMD_CLEARSTALL, 0, 0, 0, NULL);
  FnEp->Stalled = FALSE;
  if (FnEp->Queued && !EFI_ERROR (Status)) {
    Status = StartEp (Dwc, Ep);
    if (EFI_ERROR (Status)) {
      CompleteEp (Dwc, Ep, UsbTransferStatusAborted, 0, TRUE);
    }
  }

  return Status;
}

/**
  Set wMaxPacketSize of every endpoint descriptor served to the host, and
  the endpoints' own, for the connected speed.
**/
STATIC
VOID
PatchMaxPacket (
  IN DW_USB3  *Dwc,
  IN UINT16   MaxPacket
  )
{
  UINTN                    Offset;
  UINTN                    Total;
  USB_ENDPOINT_DESCRIPTOR  *EpDesc;
  UINTN                    Ep;

  Total = ((USB_CONFIG_DESCRIPTOR *)Dwc->FnConfig)->TotalLength;
  for (Offset = 0; (Offset + 2 <= Total) && (Dwc->FnConfig[Offset] != 0); Offset += Dwc->FnConfig[Offset]) {
    if (Dwc->FnConfig[Offset + 1] == USB_DESC_TYPE_ENDPOINT) {
      EpDesc                = (USB_ENDPOINT_DESCRIPTOR *)&Dwc->FnConfig[Offset];
      EpDesc->MaxPacketSize = MaxPacket;
    }
  }

  for (Ep = EP1_OUT; Ep < FN_EP_COUNT; Ep++) {
    if (Dwc->FnEp[Ep].Defined) {
      Dwc->FnEp[Ep].MaxPacket = MaxPacket;
    }
  }
}

/**
  The configuration descriptor set served at SuperSpeed: FnConfig with
  1024-byte bulk endpoints, each endpoint followed by its companion
  (USB 3.2 9.6.7: bursts of FN_SS_MAX_BURST + 1 for bulk; 2^FN_SS_MAX_STREAMS
  streams for the UAS status and data pipes), before the class-specific
  descriptors that follow it (UAS Pipe Usage).
**/
STATIC
EFI_STATUS
BuildSuperSpeedConfig (
  IN DW_USB3  *Dwc
  )
{
  UINTN                     Offset;
  UINTN                     Total;
  UINTN                     Length;
  USB_ENDPOINT_DESCRIPTOR   *EpDesc;
  UINT8                     *Companion;
  USB_INTERFACE_DESCRIPTOR  *Interface;
  BOOLEAN                   Uas;
  UINT8                     Alt;
  UINTN                     Next;
  UINTN                     Ep;

  Total  = ((USB_CONFIG_DESCRIPTOR *)Dwc->FnConfig)->TotalLength;
  Length = 0;
  Uas    = FALSE;
  Alt    = 0;
  for (Ep = EP1_OUT; Ep < FN_EP_COUNT; Ep++) {
    Dwc->FnEp[Ep].StreamSettings = 0;
  }

  for (Offset = 0; (Offset + 2 <= Total) && (Dwc->FnConfig[Offset] != 0); Offset += Dwc->FnConfig[Offset]) {
    if (Dwc->FnConfig[Offset + 1] == USB_DESC_TYPE_INTERFACE) {
      Interface = (USB_INTERFACE_DESCRIPTOR *)&Dwc->FnConfig[Offset];
      Alt       = Interface->AlternateSetting;
      Uas       = (Interface->InterfaceClass == 0x08) && (Interface->InterfaceProtocol == 0x62);
    }

    if (Length + Dwc->FnConfig[Offset] + 6 > FN_CONFIG_SIZE) {
      return EFI_OUT_OF_RESOURCES;
    }

    CopyMem (&Dwc->FnConfigSs[Length], &Dwc->FnConfig[Offset], Dwc->FnConfig[Offset]);
    Length += Dwc->FnConfig[Offset];
    if (Dwc->FnConfig[Offset + 1] != USB_DESC_TYPE_ENDPOINT) {
      continue;
    }

    EpDesc    = (USB_ENDPOINT_DESCRIPTOR *)&Dwc->FnConfigSs[Length - sizeof (USB_ENDPOINT_DESCRIPTOR)];
    Companion = &Dwc->FnConfigSs[Length];
    ZeroMem (Companion, 6);
    Companion[0] = 6;
    Companion[1] = 0x30;                             // SUPERSPEED_USB_ENDPOINT_COMPANION
    if ((EpDesc->Attributes & USB_ENDPOINT_TYPE_MASK) == USB_ENDPOINT_BULK) {
      EpDesc->MaxPacketSize = 1024;
      Companion[2]          = FN_SS_MAX_BURST;
      //
      // UAS (4.3): the status and data pipes use streams at SuperSpeed,
      // the command pipe does not. The Pipe Usage descriptor follows the
      // endpoint descriptor.
      //
      Next = Offset + Dwc->FnConfig[Offset];
      if (Uas && (Next + 3 <= Total) && (Dwc->FnConfig[Next + 1] == 0x24) && (Dwc->FnConfig[Next + 2] != 1)) {
        Companion[3] = FN_SS_MAX_STREAMS;
        Ep           = ((EpDesc->EndpointAddress & 0x0F) << 1) | (((EpDesc->EndpointAddress & USB_ENDPOINT_DIR_IN) != 0) ? 1 : 0);
        if (Alt < 8) {
          Dwc->FnEp[Ep].StreamSettings |= (UINT8)(1U << Alt);
        }
      }
    } else {
      WriteUnaligned16 ((UINT16 *)&Companion[4], EpDesc->MaxPacketSize);   // wBytesPerInterval
    }

    Length += 6;
  }

  ((USB_CONFIG_DESCRIPTOR *)Dwc->FnConfigSs)->TotalLength = (UINT16)Length;
  Dwc->FnConfigsSs[0]                                     = Dwc->FnConfigSs;
  return EFI_SUCCESS;
}

/**
  @retval TRUE  Ep belongs to the current alternate setting of its
                interface.
**/
STATIC
BOOLEAN
InCurrentSetting (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep
  )
{
  DW_USB3_FN_EP  *FnEp;

  FnEp = &Dwc->FnEp[Ep];
  return FnEp->Defined && ((FnEp->AltSettings & (1U << Dwc->FnAltSetting[FnEp->Interface])) != 0);
}

/**
  A stream capable endpoint just enabled (as Linux dwc3): the host may
  prime it before the first START_TRANSFER, which the controller would
  miss; a no-op transfer started and ended at once makes the next
  START_TRANSFER send ERDY to begin the stream. Streams the host rejects
  (NoStream) are restarted until the host is seen to prime the endpoint
  by itself (DwUsb3FnEpEvent).
**/
STATIC
VOID
PrimeStreams (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep
  )
{
  DW_USB3_FN_EP  *FnEp;
  UINT32         Resource;

  FnEp = &Dwc->FnEp[Ep];
  ZeroMem (FnEp->Trb, 2 * sizeof (DWC3_TRB));    // not owned by the controller: moves nothing
  MemoryFence ();
  if (!EFI_ERROR (StartStreamTransfer (Dwc, Ep, FnEp->TrbDevice, 0, &Resource))) {
    EndTransfer (Dwc, Ep, Resource);
  }

  FnEp->ForceRestart   = TRUE;
  FnEp->FirstPrimed    = FALSE;
  FnEp->IgnoreNoStream = TRUE;
}

/**
  Enable the endpoints of Interface's current alternate setting (all
  interfaces: MAX_UINTN) with their data sequence reset, and start the
  transfers queued on them.
**/
STATIC
EFI_STATUS
EnableEndpoints (
  IN DW_USB3  *Dwc,
  IN UINTN    Interface
  )
{
  EFI_STATUS     Status;
  UINTN          Ep;
  UINT32         Enable;
  DW_USB3_FN_EP  *FnEp;

  Enable = 0;
  Status = EFI_SUCCESS;
  for (Ep = EP1_OUT; (Ep < FN_EP_COUNT) && !EFI_ERROR (Status); Ep++) {
    FnEp = &Dwc->FnEp[Ep];
    if (!InCurrentSetting (Dwc, Ep) || ((Interface != MAX_UINTN) && (FnEp->Interface != Interface))) {
      continue;
    }

    FnEp->Streams = (FnEp->MaxPacket == 1024) &&
                    ((FnEp->StreamSettings & (1U << Dwc->FnAltSetting[FnEp->Interface])) != 0);
    Status  = ConfigureEndpoint (Dwc, Ep, FnEp->Type, FnEp->MaxPacket, DEPCFG_ACTION_INIT, FnEp->Streams);
    Enable |= 1U << Ep;
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: UsbFn endpoint configuration: %r\n", Status));
    return Status;
  }

  MmioOr32 (Dwc->Base + DWC3_DALEPENA, Enable);
  for (Ep = EP1_OUT; Ep < FN_EP_COUNT; Ep++) {
    FnEp = &Dwc->FnEp[Ep];
    if ((Enable & (1U << Ep)) == 0) {
      continue;
    }

    FnEp->Enabled = TRUE;
    FnEp->Stalled = FALSE;
    if (FnEp->Streams) {
      PrimeStreams (Dwc, Ep);
    }

    if (FnEp->Queued && !FnEp->Started && EFI_ERROR (StartEp (Dwc, Ep))) {
      CompleteEp (Dwc, Ep, UsbTransferStatusAborted, 0, TRUE);
    }
  }

  DEBUG ((DEBUG_INFO, "DwUsb3: UsbFn endpoints 0x%x enabled\n", Enable));
  return EFI_SUCCESS;
}

/**
  Disable the endpoints of Interface (all interfaces: MAX_UINTN), their
  transfers aborted (with a message).
**/
STATIC
VOID
DisableEndpoints (
  IN DW_USB3  *Dwc,
  IN UINTN    Interface
  )
{
  UINTN          Ep;
  UINT32         Disable;
  DW_USB3_FN_EP  *FnEp;

  Disable = 0;
  for (Ep = EP1_OUT; Ep < FN_EP_COUNT; Ep++) {
    FnEp = &Dwc->FnEp[Ep];
    if ((Interface != MAX_UINTN) && (!FnEp->Defined || (FnEp->Interface != Interface))) {
      continue;
    }

    if (FnEp->Queued) {
      AbortEp (Dwc, Ep, TRUE);
    }

    FnEp->Enabled = FALSE;
    FnEp->Stalled = FALSE;
    FnEp->Streams = FALSE;
    Disable      |= 1U << Ep;
  }

  MmioAnd32 (Dwc->Base + DWC3_DALEPENA, ~(Disable & ~(UINT32)(BIT0 | BIT1)));
}

EFI_STATUS
DwUsb3FnConfigure (
  IN DW_USB3  *Dwc
  )
{
  EFI_STATUS  Status;
  UINTN       Ep;

  if (Dwc->Configured) {
    return EFI_SUCCESS;
  }

  //
  // A transfer resource for every endpoint of every alternate setting;
  // the endpoints of alternate setting 0 enabled.
  //
  ZeroMem (Dwc->FnAltSetting, sizeof (Dwc->FnAltSetting));
  Status = EpCommand (Dwc, EP0_OUT, DEPCMD_DEPSTARTCFG | DEPCMD_PARAM (2), 0, 0, 0, NULL);
  for (Ep = EP1_OUT; (Ep < FN_EP_COUNT) && !EFI_ERROR (Status); Ep++) {
    if (Dwc->FnEp[Ep].Defined) {
      Status = EpCommand (Dwc, Ep, DEPCMD_SETTRANSFRESOURCE, 1, 0, 0, NULL);
    }
  }

  if (!EFI_ERROR (Status)) {
    Status = EnableEndpoints (Dwc, MAX_UINTN);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: UsbFn configuration: %r\n", Status));
    return Status;
  }

  Dwc->Configured = TRUE;
  return EFI_SUCCESS;
}

VOID
DwUsb3FnUnconfigure (
  IN DW_USB3  *Dwc
  )
{
  DisableEndpoints (Dwc, MAX_UINTN);
  ZeroMem (Dwc->FnAltSetting, sizeof (Dwc->FnAltSetting));
  Dwc->Configured = FALSE;
}

/**
  SET_INTERFACE: the endpoints of the old setting disabled (transfers
  aborted), those of the new one enabled with their data sequence reset
  (also when the setting does not change, USB 2.0 9.1.1.5).
**/
STATIC
EFI_STATUS
SetInterface (
  IN DW_USB3  *Dwc,
  IN UINT16   Interface,
  IN UINT16   AltSetting
  )
{
  if (!Dwc->Configured || (Interface >= FN_MAX_INTERFACES) || (AltSetting >= FN_MAX_ALT_SETTINGS) ||
      ((Dwc->FnAltSettings[Interface] & (1U << AltSetting)) == 0))
  {
    return EFI_INVALID_PARAMETER;
  }

  DisableEndpoints (Dwc, Interface);
  Dwc->FnAltSetting[Interface] = (UINT8)AltSetting;
  DEBUG ((DEBUG_INFO, "DwUsb3: UsbFn interface %u: alternate setting %u\n", Interface, AltSetting));
  return EnableEndpoints (Dwc, Interface);
}

INTN
DwUsb3FnGetInterface (
  IN  DW_USB3  *Dwc,
  IN  UINT16   Interface,
  OUT UINT8    *Buffer
  )
{
  if (!Dwc->Configured || (Interface >= FN_MAX_INTERFACES) || (Dwc->FnAltSettings[Interface] == 0)) {
    return -1;
  }

  Buffer[0] = Dwc->FnAltSetting[Interface];
  return 1;
}

VOID
DwUsb3FnHostHalt (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN BOOLEAN  Halt
  )
{
  if ((Ep < FN_EP_COUNT) && Dwc->FnEp[Ep].Enabled) {
    SetHalt (Dwc, Ep, Halt);
  }
}

BOOLEAN
DwUsb3FnHalted (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep
  )
{
  return (Ep < FN_EP_COUNT) && Dwc->FnEp[Ep].Stalled;
}

/**
  Stream event of a stream capable endpoint (Linux dwc3
  dwc3_gadget_endpoint_stream_event). A host that rejected a stream
  (NoStream: nothing queued on it yet) should prime the endpoint once it
  has, the controller then sends ERDY by itself; until a host is seen to
  do so, the transfer is ended and started again, which also sends ERDY.
**/
STATIC
VOID
StreamEvent (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Event
  )
{
  DW_USB3_FN_EP  *FnEp;

  FnEp = &Dwc->FnEp[Ep];
  if (DEPEVT_STATUS (Event) == DEPEVT_STREAM_FOUND) {
    FnEp->FirstPrimed = TRUE;
  } else if (DEPEVT_PARAMETERS (Event) == DEPEVT_STREAM_PRIME) {
    if (FnEp->ForceRestart) {
      if (FnEp->FirstPrimed) {
        FnEp->ForceRestart = FALSE;
      } else {
        FnEp->FirstPrimed = TRUE;
      }
    }
  } else if (DEPEVT_PARAMETERS (Event) == DEPEVT_STREAM_NOSTREAM) {
    if (!FnEp->IgnoreNoStream && FnEp->ForceRestart && FnEp->Started && FnEp->Streams) {
      EndTransfer (Dwc, Ep, FnEp->Resource);
      FnEp->Started        = FALSE;
      FnEp->IgnoreNoStream = TRUE;              // END_TRANSFER makes one too
      if (EFI_ERROR (StartEp (Dwc, Ep))) {
        CompleteEp (Dwc, Ep, UsbTransferStatusAborted, 0, TRUE);
      }

      return;
    }
  }

  FnEp->IgnoreNoStream = FALSE;
}

VOID
DwUsb3FnEpEvent (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Event
  )
{
  DW_USB3_FN_EP  *FnEp;
  DWC3_TRB       *Last;

  if (Ep >= FN_EP_COUNT) {
    return;
  }

  FnEp = &Dwc->FnEp[Ep];
  if (DEPEVT_TYPE (Event) == DEPEVT_STREAMEVT) {
    StreamEvent (Dwc, Ep, Event);
    return;
  }

  if ((DEPEVT_TYPE (Event) != DEPEVT_XFERCOMPLETE) || !FnEp->Started) {
    return;
  }

  //
  // A completion of a transfer that was ended meanwhile (abort, halt) may
  // still sit in the event buffer: the TRBs of the transfer now in flight
  // are still owned by the controller then.
  //
  Last = ((FnEp->Trb[0].Ctrl & TRB_CTRL_CHN) != 0) ? &FnEp->Trb[1] : &FnEp->Trb[0];
  if ((*(volatile UINT32 *)&Last->Ctrl & TRB_CTRL_HWO) != 0) {
    //
    // An OUT split into client buffer + bounce that ended with a short
    // packet in Trb[0]: the controller skips Trb[1] and leaves it owned
    // (as Linux dwc3 sees it), so the transfer is done all the same.
    //
    if (EP_IS_IN (Ep) || (FnEp->TailLength == 0) ||
        ((*(volatile UINT32 *)&FnEp->Trb[0].Ctrl & TRB_CTRL_HWO) != 0) ||
        ((*(volatile UINT32 *)&FnEp->Trb[0].Size & TRB_SIZE_MASK) == 0))
    {
      return;
    }

    FnEp->Trb[1].Ctrl &= ~TRB_CTRL_HWO;
  }

  CompleteEp (Dwc, Ep, UsbTransferStatusComplete, BytesDone (FnEp), TRUE);
}

//
// Control endpoint
//
STATIC
VOID
Ep0ClientStatus (
  IN DW_USB3  *Dwc
  )
{
  Dwc->Ep0ThreeStage = FALSE;
  if (Dwc->Ep0StatusReady) {
    Dwc->Ep0State = Ep0Status;
    Ep0StartTrb (Dwc, EP0_IN, 0, TRBCTL_CONTROL_STATUS2);
  } else {
    Dwc->Ep0State = Ep0WaitStatus;               // started on "transfer not ready (status)"
  }
}

BOOLEAN
DwUsb3FnForwardSetup (
  IN DW_USB3             *Dwc,
  IN USB_DEVICE_REQUEST  *Request
  )
{
  UINT8  Type;

  Type = (UINT8)(Request->Value >> 8);
  if ((Request->RequestType == USB_TARGET_INTERFACE) && (Request->Request == USB_REQ_SET_INTERFACE)) {
    //
    // Ours, then the client's (it may have to switch transports): its
    // endpoints already follow the new setting when it sees the request.
    //
    if ((Request->Length != 0) || EFI_ERROR (SetInterface (Dwc, Request->Index, Request->Value))) {
      Ep0Stall (Dwc);
      return TRUE;
    }
  } else if (((Request->RequestType & 0x60) == 0) &&
             ((Request->Length == 0) || ((Request->RequestType & USB_ENDPOINT_DIR_IN) != 0) ||
              (Request->Request == 0x30)) &&     // SET_SEL: its OUT data is dropped
             ((Request->Request != USB_REQ_GET_DESCRIPTOR) ||
              (Type == USB_DESC_TYPE_DEVICE) || (Type == USB_DESC_TYPE_CONFIG) || (Type == 0x06) ||
              (Type == 0x0F)))                   // BOS
  {
    return FALSE;                                // standard, ours
  }

  Dwc->Ep0Request     = *Request;
  Dwc->Ep0Delivered   = FALSE;
  Dwc->Ep0StatusReady = FALSE;
  Dwc->Ep0ClientData  = FALSE;
  Dwc->Ep0ThreeStage  = (Request->Length != 0);
  Dwc->Ep0State       = Ep0WaitClient;
  Dwc->Ep0MsgSlot     = Dwc->FnMsgTail;
  if (!QueueMessage (Dwc, EfiUsbMsgSetupPacket, Request, sizeof (EFI_USB_DEVICE_REQUEST))) {
    Ep0Stall (Dwc);
  }

  return TRUE;
}

/**
  The client's answer to the setup packet: data stage or acceptance.
  TPL_NOTIFY.
**/
STATIC
EFI_STATUS
Ep0Transfer (
  IN     DW_USB3                       *Dwc,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  )
{
  USB_DEVICE_REQUEST  *Request;
  BOOLEAN             DataIn;
  UINT32              Ctrl;

  if (!Dwc->Running || (Dwc->Ep0State != Ep0WaitClient)) {
    return EFI_NOT_READY;
  }

  Request = &Dwc->Ep0Request;
  if (Request->Length == 0) {
    if (*BufferSize != 0) {
      return EFI_INVALID_PARAMETER;
    }

    Ep0ClientStatus (Dwc);
    return EFI_SUCCESS;
  }

  DataIn = (Request->RequestType & USB_ENDPOINT_DIR_IN) != 0;
  if (DataIn != (Direction == EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc->Ep0DataIn       = DataIn;
  Dwc->Ep0ClientBuffer = Buffer;
  Dwc->Ep0ClientData   = TRUE;
  Dwc->Ep0State        = Ep0Data;
  if (!DataIn) {
    if (Request->Length > FN_CONFIG_SIZE) {      // the EP0 buffer
      Ep0Stall (Dwc);
      return EFI_BAD_BUFFER_SIZE;
    }

    Dwc->Ep0ClientLength = MIN (*BufferSize, Request->Length);
    Dwc->Ep0TrbLength    = ALIGN_VALUE (Request->Length, EP0_MAX_PACKET);
    Ep0StartTrb (Dwc, EP0_OUT, Dwc->Ep0TrbLength, TRBCTL_CONTROL_DATA);
    return EFI_SUCCESS;
  }

  Dwc->Ep0ClientLength = MIN (MIN (*BufferSize, Request->Length), FN_CONFIG_SIZE);
  Dwc->Ep0TrbLength    = (UINT32)Dwc->Ep0ClientLength;
  CopyMem (Dwc->Ep0Buffer, Buffer, Dwc->Ep0ClientLength);
  if ((Dwc->Ep0ClientLength < Request->Length) && (Dwc->Ep0ClientLength != 0) &&
      ((Dwc->Ep0ClientLength % EP0_MAX_PACKET) == 0))
  {
    //
    // Shorter than asked for and a whole number of max packets: end the
    // data stage with a zero-length packet (second TRB of the EP0 page).
    //
    Ctrl = TRB_CTRL_TRBCTL (TRBCTL_CONTROL_DATA) | TRB_CTRL_ISP_IMI;
    FillTrb (&Dwc->Ep0Trb[1], Dwc->Ep0BufferDevice, 0, Ctrl | TRB_CTRL_LST | TRB_CTRL_IOC);
    FillTrb (&Dwc->Ep0Trb[0], Dwc->Ep0BufferDevice, Dwc->Ep0TrbLength, Ctrl | TRB_CTRL_CHN);
    StartTransfer (Dwc, EP0_IN, Dwc->Ep0TrbDevice, NULL);
  } else {
    Ep0StartTrb (Dwc, EP0_IN, Dwc->Ep0TrbLength, TRBCTL_CONTROL_DATA);
  }

  return EFI_SUCCESS;
}

VOID
DwUsb3FnEp0DataDone (
  IN DW_USB3  *Dwc,
  IN UINT32   Remaining
  )
{
  EFI_USBFN_TRANSFER_RESULT  Result;
  UINTN                      Bytes;

  Dwc->Ep0ClientData = FALSE;
  Bytes              = Dwc->Ep0TrbLength - MIN (Remaining, Dwc->Ep0TrbLength);
  Bytes              = MIN (Bytes, Dwc->Ep0ClientLength);
  if (!Dwc->Ep0DataIn) {
    CopyMem (Dwc->Ep0ClientBuffer, Dwc->Ep0Buffer, Bytes);
  }

  Result.BytesTransferred = Bytes;
  Result.TransferStatus   = UsbTransferStatusComplete;
  Result.EndpointIndex    = 0;
  Result.Direction        = Dwc->Ep0DataIn ? EfiUsbEndpointDirectionDeviceTx : EfiUsbEndpointDirectionDeviceRx;
  Result.Buffer           = Dwc->Ep0ClientBuffer;
  QueueMessage (
    Dwc,
    Dwc->Ep0DataIn ? EfiUsbMsgEndpointStatusChangedTx : EfiUsbMsgEndpointStatusChangedRx,
    &Result,
    sizeof (Result)
    );
}

//
// Bus events
//
VOID
DwUsb3FnBusEvent (
  IN DW_USB3  *Dwc,
  IN UINT32   Event
  )
{
  UINT32  Speed;

  switch (DEVT_TYPE (Event)) {
    case DEVT_DISCONNECT:
      if (Dwc->FnAttached) {
        Dwc->FnAttached = FALSE;
        QueueMessage (Dwc, EfiUsbMsgBusEventDetach, NULL, 0);
      }

      Dwc->FnSuspended   = FALSE;
      Dwc->Ep0ClientData = FALSE;
      break;

    case DEVT_USBRST:
      if (!Dwc->FnAttached) {
        Dwc->FnAttached = TRUE;
        QueueMessage (Dwc, EfiUsbMsgBusEventAttach, NULL, 0);
      }

      //
      // A control transfer cut by the reset: back to waiting for a SETUP
      // (as Linux dwc3 does). Not with a TRB of it in flight.
      //
      if ((Dwc->Ep0State == Ep0WaitClient) || (Dwc->Ep0State == Ep0WaitStatus)) {
        Dwc->Ep0ClientData = FALSE;
        Ep0Stall (Dwc);
      }

      Dwc->FnSuspended = FALSE;
      QueueMessage (Dwc, EfiUsbMsgBusEventReset, NULL, 0);
      break;

    case DEVT_CONNECTDONE:
      Speed = MmioRead32 (Dwc->Base + DWC3_DSTS) & DSTS_CONNECTSPD;
      switch (Speed) {
        case 0:
          Dwc->FnSpeed = UsbBusSpeedHigh;
          break;
        case 2:
          Dwc->FnSpeed = UsbBusSpeedLow;
          break;
        case 1:
        case 3:
          Dwc->FnSpeed = UsbBusSpeedFull;
          break;
        default:
          Dwc->FnSpeed = UsbBusSpeedSuper;
          break;
      }

      PatchMaxPacket (Dwc, (Dwc->FnSpeed == UsbBusSpeedHigh) ? 512 : (Dwc->FnSpeed == UsbBusSpeedSuper) ? 1024 : 64);
      QueueMessage (Dwc, EfiUsbMsgBusEventSpeed, &Dwc->FnSpeed, sizeof (Dwc->FnSpeed));
      break;

    case DEVT_ULSTCHNG:
      if ((DEVT_LINK_STATE (Event) == LINK_STATE_U3) && !Dwc->FnSuspended) {
        Dwc->FnSuspended = TRUE;
        QueueMessage (Dwc, EfiUsbMsgBusEventSuspend, NULL, 0);
      } else if ((DEVT_LINK_STATE (Event) == LINK_STATE_U0) && Dwc->FnSuspended) {
        Dwc->FnSuspended = FALSE;
        QueueMessage (Dwc, EfiUsbMsgBusEventResume, NULL, 0);
      }

      break;

    default:
      break;
  }
}

VOID
DwUsb3FnDetach (
  IN DW_USB3  *Dwc
  )
{
  DwUsb3FnUnconfigure (Dwc);
  DwUsb3FnBusEvent (Dwc, DEVT_DISCONNECT << 8);
}

//
// EFI_USBFN_IO_PROTOCOL
//

/**
  Let the role poll and the event timer leave the controller alone while
  a client call reconfigures it. Returns the TPL to restore.
**/
STATIC
EFI_TPL
LockController (
  IN DW_USB3  *Dwc
  )
{
  EFI_TPL  OldTpl;

  OldTpl      = gBS->RaiseTPL (TPL_CALLBACK);
  Dwc->InPoll = TRUE;
  return OldTpl;
}

STATIC
VOID
UnlockController (
  IN DW_USB3  *Dwc,
  IN EFI_TPL  OldTpl
  )
{
  Dwc->InPoll = FALSE;
  gBS->RestoreTPL (OldTpl);
}

/**
  Run the event drain now (the timer does it every millisecond): client
  calls see the controller state as of the call.
**/
STATIC
VOID
Drain (
  IN DW_USB3  *Dwc
  )
{
  if (!Dwc->InPoll && (Dwc->Role == DwUsb3RoleDevice)) {
    DwUsb3GadgetDrain (Dwc);
  }
}

STATIC
EFI_STATUS
EFIAPI
FnDetectPort (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  OUT EFI_USBFN_PORT_TYPE    *PortType
  )
{
  DW_USB3  *Dwc;

  if ((This == NULL) || (PortType == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Role != DwUsb3RoleDevice) {
    return EFI_NOT_READY;
  }

  *PortType = EfiUsbStandardDownstreamPort;      // no charger detection
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnConfigureEnableEndpoints (
  IN EFI_USBFN_IO_PROTOCOL  *This,
  IN EFI_USB_DEVICE_INFO    *DeviceInfo
  )
{
  DW_USB3                  *Dwc;
  EFI_USB_CONFIG_INFO      *ConfigInfo;
  EFI_USB_INTERFACE_INFO   *IfInfo;
  USB_ENDPOINT_DESCRIPTOR  *EpDesc;
  USB_CONFIG_DESCRIPTOR    *Config;
  UINTN                    Length;
  UINTN                    If;
  UINTN                    Index;
  UINTN                    Ep;
  UINT8                    Interface;
  UINT8                    Alt;
  DW_USB3_FN_EP            *FnEp;
  EFI_TPL                  OldTpl;
  EFI_STATUS               Status;

  if ((This == NULL) || (DeviceInfo == NULL) || (DeviceInfo->DeviceDescriptor == NULL) ||
      (DeviceInfo->DeviceDescriptor->NumConfigurations != 1) || (DeviceInfo->ConfigInfoTable == NULL) ||
      (DeviceInfo->ConfigInfoTable[0] == NULL) || (DeviceInfo->ConfigInfoTable[0]->ConfigDescriptor == NULL))
  {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return EFI_NOT_READY;
  }

  if (Dwc->GadgetStarted) {
    return EFI_ALREADY_STARTED;
  }

  //
  // Configuration descriptor set as served to the host, endpoint table.
  //
  for (Ep = EP1_OUT; Ep < FN_EP_COUNT; Ep++) {
    Dwc->FnEp[Ep].Defined     = FALSE;
    Dwc->FnEp[Ep].AltSettings = 0;
  }

  ZeroMem (Dwc->FnAltSettings, sizeof (Dwc->FnAltSettings));
  ConfigInfo = DeviceInfo->ConfigInfoTable[0];
  Config     = (USB_CONFIG_DESCRIPTOR *)Dwc->FnConfig;
  CopyMem (Config, ConfigInfo->ConfigDescriptor, sizeof (USB_CONFIG_DESCRIPTOR));
  Config->Length = sizeof (USB_CONFIG_DESCRIPTOR);
  Length         = sizeof (USB_CONFIG_DESCRIPTOR);
  if ((Config->NumInterfaces != 0) && (ConfigInfo->InterfaceInfoTable == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // InterfaceInfoTable has NumInterfaces entries, one per interface
  // descriptor: alternate settings are entries of their own (after the
  // interface's setting 0). bNumInterfaces served to the host counts the
  // interfaces. An endpoint descriptor longer than 7 bytes carries the
  // class-specific descriptors that follow it (e.g. UAS Pipe Usage).
  //
  for (If = 0; If < Config->NumInterfaces; If++) {
    IfInfo = ConfigInfo->InterfaceInfoTable[If];
    if ((IfInfo == NULL) || (IfInfo->InterfaceDescriptor == NULL) ||
        ((IfInfo->InterfaceDescriptor->NumEndpoints != 0) && (IfInfo->EndpointDescriptorTable == NULL)))
    {
      return EFI_INVALID_PARAMETER;
    }

    Interface = IfInfo->InterfaceDescriptor->InterfaceNumber;
    Alt       = IfInfo->InterfaceDescriptor->AlternateSetting;
    if ((Interface >= FN_MAX_INTERFACES) || (Alt >= FN_MAX_ALT_SETTINGS) || ((Dwc->FnAltSettings[Interface] & (1U << Alt)) != 0)) {
      return EFI_INVALID_PARAMETER;
    }

    if (Length + sizeof (USB_INTERFACE_DESCRIPTOR) > FN_CONFIG_SIZE) {
      return EFI_OUT_OF_RESOURCES;
    }

    Dwc->FnAltSettings[Interface] |= (UINT8)(1U << Alt);
    CopyMem (&Dwc->FnConfig[Length], IfInfo->InterfaceDescriptor, sizeof (USB_INTERFACE_DESCRIPTOR));
    Dwc->FnConfig[Length] = sizeof (USB_INTERFACE_DESCRIPTOR);
    Length               += sizeof (USB_INTERFACE_DESCRIPTOR);
    for (Index = 0; Index < IfInfo->InterfaceDescriptor->NumEndpoints; Index++) {
      EpDesc = IfInfo->EndpointDescriptorTable[Index];
      if ((EpDesc == NULL) || (EpDesc->Length < sizeof (USB_ENDPOINT_DESCRIPTOR))) {
        return EFI_INVALID_PARAMETER;
      }

      Ep = ((EpDesc->EndpointAddress & 0x0F) << 1) | (((EpDesc->EndpointAddress & USB_ENDPOINT_DIR_IN) != 0) ? 1 : 0);
      if ((Ep <= EP0_IN) || ((EpDesc->Attributes & USB_ENDPOINT_TYPE_MASK) != USB_ENDPOINT_BULK)) {
        DEBUG ((DEBUG_ERROR, "DwUsb3: UsbFn endpoint 0x%02x: only bulk endpoints are supported\n", EpDesc->EndpointAddress));
        return EFI_UNSUPPORTED;
      }

      //
      // An endpoint may serve several alternate settings of one interface.
      //
      FnEp = &Dwc->FnEp[Ep];
      if (FnEp->Defined && ((FnEp->Interface != Interface) || ((FnEp->AltSettings & (1U << Alt)) != 0))) {
        return EFI_INVALID_PARAMETER;
      }

      if (Length + EpDesc->Length > FN_CONFIG_SIZE) {
        return EFI_OUT_OF_RESOURCES;
      }

      FnEp->Defined      = TRUE;
      FnEp->Interface    = Interface;
      FnEp->AltSettings |= (UINT8)(1U << Alt);
      FnEp->Type         = USB_ENDPOINT_BULK;
      FnEp->MaxPacket    = 512;
      CopyMem (&Dwc->FnConfig[Length], EpDesc, EpDesc->Length);
      Dwc->FnConfig[Length] = sizeof (USB_ENDPOINT_DESCRIPTOR);
      Length               += EpDesc->Length;
    }
  }

  for (Interface = 0, Config->NumInterfaces = 0; Interface < FN_MAX_INTERFACES; Interface++) {
    if (Dwc->FnAltSettings[Interface] != 0) {
      if ((Dwc->FnAltSettings[Interface] & BIT0) == 0) {
        return EFI_INVALID_PARAMETER;            // no alternate setting 0
      }

      Config->NumInterfaces++;
    }
  }

  Config->TotalLength = (UINT16)Length;
  PatchMaxPacket (Dwc, 512);
  Status = BuildSuperSpeedConfig (Dwc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CopyMem (&Dwc->FnDeviceDescriptor, DeviceInfo->DeviceDescriptor, sizeof (USB_DEVICE_DESCRIPTOR));
  Dwc->FnDeviceDescriptor.Length         = sizeof (USB_DEVICE_DESCRIPTOR);
  Dwc->FnDeviceDescriptor.MaxPacketSize0 = EP0_MAX_PACKET;
  Dwc->FnConfigs[0]                      = Dwc->FnConfig;
  Dwc->DeviceDescriptor                  = &Dwc->FnDeviceDescriptor;
  Dwc->Descriptors                       = Dwc->FnConfigs;

  //
  // Connect now if the port is in device role, from a core reset (a
  // previous client's stop left the event buffer and endpoints disabled);
  // otherwise the role switch does (SwitchRole: GadgetStarted).
  //
  OldTpl             = LockController (Dwc);
  Dwc->GadgetStarted = TRUE;
  Status             = EFI_SUCCESS;
  if (Dwc->Role == DwUsb3RoleDevice) {
    Status = DwUsb3RestartDevice (Dwc);
  }

  UnlockController (Dwc, OldTpl);
  DEBUG ((DEBUG_INFO, "DwUsb3: 0x%lx: UsbFn client started (VID 0x%04x PID 0x%04x, role %u): %r\n", (UINT64)Dwc->Base,
    Dwc->FnDeviceDescriptor.IdVendor, Dwc->FnDeviceDescriptor.IdProduct, Dwc->Role, Status));
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
FnGetEndpointMaxPacketSize (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  IN  EFI_USB_ENDPOINT_TYPE  EndpointType,
  IN  EFI_USB_BUS_SPEED      BusSpeed,
  OUT UINT16                 *MaxPacketSize
  )
{
  if ((This == NULL) || (MaxPacketSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  switch (EndpointType) {
    case UsbEndpointControl:
      *MaxPacketSize = (BusSpeed == UsbBusSpeedSuper) ? 512 : (BusSpeed == UsbBusSpeedLow) ? 8 : 64;
      return EFI_SUCCESS;

    case UsbEndpointBulk:
      if ((BusSpeed == UsbBusSpeedLow) || (BusSpeed > UsbBusSpeedMaximum)) {
        return EFI_INVALID_PARAMETER;
      }

      *MaxPacketSize = (BusSpeed == UsbBusSpeedFull) ? 64 : (BusSpeed == UsbBusSpeedSuper) ? 1024 : 512;
      return EFI_SUCCESS;

    default:
      return EFI_INVALID_PARAMETER;
  }
}

STATIC
EFI_STATUS
EFIAPI
FnGetDeviceInfo (
  IN     EFI_USBFN_IO_PROTOCOL     *This,
  IN     EFI_USBFN_DEVICE_INFO_ID  Id,
  IN OUT UINTN                     *BufferSize,
  OUT    VOID                      *Buffer OPTIONAL
  )
{
  if ((This == NULL) || (BufferSize == NULL) || ((*BufferSize != 0) && (Buffer == NULL)) ||
      (Id == EfiUsbDeviceInfoUnknown) || (Id > EfiUsbDeviceInfoProductName))
  {
    return EFI_INVALID_PARAMETER;
  }

  return EFI_UNSUPPORTED;                        // the IP knows no strings: the class driver's
}

STATIC
EFI_STATUS
EFIAPI
FnGetVendorIdProductId (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  OUT UINT16                 *Vid,
  OUT UINT16                 *Pid
  )
{
  DW_USB3  *Dwc;

  if ((This == NULL) || (Vid == NULL) || (Pid == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if ((Dwc->Owner != DwUsb3OwnerUsbFn) || !Dwc->GadgetStarted) {
    return EFI_NOT_FOUND;
  }

  *Vid = Dwc->FnDeviceDescriptor.IdVendor;
  *Pid = Dwc->FnDeviceDescriptor.IdProduct;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnAbortTransfer (
  IN EFI_USBFN_IO_PROTOCOL         *This,
  IN UINT8                         EndpointIndex,
  IN EFI_USBFN_ENDPOINT_DIRECTION  Direction
  )
{
  DW_USB3  *Dwc;
  UINTN    Ep;
  EFI_TPL  OldTpl;

  if ((This == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return EFI_NOT_READY;
  }

  if (EndpointIndex == 0) {
    return EFI_SUCCESS;                          // EP0 stages are the driver's
  }

  Ep = PhysicalEp (EndpointIndex, Direction);
  if (!Dwc->FnEp[Ep].Defined) {
    return EFI_INVALID_PARAMETER;
  }

  Drain (Dwc);                                   // a completion already reported wins
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dwc->FnEp[Ep].Queued) {
    AbortEp (Dwc, Ep, FALSE);
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnGetEndpointStallState (
  IN     EFI_USBFN_IO_PROTOCOL         *This,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN OUT BOOLEAN                       *State
  )
{
  DW_USB3  *Dwc;
  UINTN    Ep;

  if ((This == NULL) || (State == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  Ep  = PhysicalEp (EndpointIndex, Direction);
  if ((EndpointIndex != 0) && !Dwc->FnEp[Ep].Defined) {
    return EFI_INVALID_PARAMETER;
  }

  *State = (EndpointIndex != 0) && Dwc->FnEp[Ep].Stalled;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnSetEndpointStallState (
  IN     EFI_USBFN_IO_PROTOCOL         *This,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN OUT BOOLEAN                       *State
  )
{
  DW_USB3     *Dwc;
  UINTN       Ep;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  if ((This == NULL) || (State == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return EFI_NOT_READY;
  }

  Status = EFI_SUCCESS;
  if (EndpointIndex == 0) {
    //
    // Refuse the request the client was given (the controller clears an
    // EP0 stall by itself on the next SETUP).
    //
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    if (*State && Dwc->Running && (Dwc->Ep0State == Ep0WaitClient)) {
      Ep0Stall (Dwc);                            // not once a data stage TRB is out: it shares the EP0 TRB
    }

    gBS->RestoreTPL (OldTpl);
    return EFI_SUCCESS;
  }

  Ep = PhysicalEp (EndpointIndex, Direction);
  if (!Dwc->FnEp[Ep].Defined) {
    return EFI_INVALID_PARAMETER;
  }

  Drain (Dwc);
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dwc->Running && Dwc->FnEp[Ep].Enabled) {
    Status = SetHalt (Dwc, Ep, *State);
  } else {
    Dwc->FnEp[Ep].Stalled = FALSE;               // SET_CONFIGURATION clears halts anyway
  }

  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC
UINTN
MessagePayloadSize (
  IN EFI_USBFN_MESSAGE  Message
  )
{
  switch (Message) {
    case EfiUsbMsgSetupPacket:
      return sizeof (EFI_USB_DEVICE_REQUEST);
    case EfiUsbMsgEndpointStatusChangedRx:
    case EfiUsbMsgEndpointStatusChangedTx:
      return sizeof (EFI_USBFN_TRANSFER_RESULT);
    case EfiUsbMsgBusEventSpeed:
      return sizeof (EFI_USB_BUS_SPEED);
    default:
      return 0;
  }
}

STATIC
EFI_STATUS
EFIAPI
FnEventHandler (
  IN     EFI_USBFN_IO_PROTOCOL      *This,
  OUT    EFI_USBFN_MESSAGE          *Message,
  IN OUT UINTN                      *PayloadSize,
  OUT    EFI_USBFN_MESSAGE_PAYLOAD  *Payload
  )
{
  DW_USB3         *Dwc;
  EFI_TPL         OldTpl;
  DW_USB3_FN_MSG  *Msg;
  UINTN           Size;

  if ((This == NULL) || (Message == NULL) || (PayloadSize == NULL) || (Payload == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return EFI_NOT_READY;
  }

  //
  // A setup packet the client took last time and did not answer.
  //
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dwc->Running && (Dwc->Ep0State == Ep0WaitClient) && Dwc->Ep0Delivered) {
    if (Dwc->Ep0Request.Length == 0) {
      Ep0ClientStatus (Dwc);
    } else {
      DEBUG ((DEBUG_INFO, "DwUsb3: UsbFn: request %02x %02x not answered, stalled\n",
        Dwc->Ep0Request.RequestType, Dwc->Ep0Request.Request));
      Ep0Stall (Dwc);
    }
  }

  gBS->RestoreTPL (OldTpl);

  Drain (Dwc);

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Dwc->FnMsgHead == Dwc->FnMsgTail) {
    gBS->RestoreTPL (OldTpl);
    *Message     = EfiUsbMsgNone;
    *PayloadSize = 0;
    return EFI_SUCCESS;
  }

  Msg  = &Dwc->FnMsg[Dwc->FnMsgHead];
  Size = MessagePayloadSize (Msg->Message);
  if (*PayloadSize < Size) {
    gBS->RestoreTPL (OldTpl);
    *PayloadSize = Size;
    return EFI_BUFFER_TOO_SMALL;
  }

  *Message     = Msg->Message;
  *PayloadSize = Size;
  CopyMem (Payload, &Msg->Payload, Size);
  if ((Msg->Message == EfiUsbMsgSetupPacket) && (Dwc->FnMsgHead == Dwc->Ep0MsgSlot)) {
    Dwc->Ep0Delivered = TRUE;                    // the request EP0 waits on, not an older one
  }

  Dwc->FnMsgHead = (Dwc->FnMsgHead + 1) % FN_MSG_QUEUE_SIZE;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

/**
  @retval TRUE  Buffer (Length bytes) lies in an AllocateTransferBuffer
                allocation; *Device is its bus address.
**/
STATIC
BOOLEAN
DmaBufferAddress (
  IN  DW_USB3               *Dwc,
  IN  VOID                  *Buffer,
  IN  UINTN                 Length,
  OUT EFI_PHYSICAL_ADDRESS  *Device
  )
{
  DW_USB3_DMA_BUFFER  *Entry;
  UINTN               Index;
  UINTN               Offset;

  for (Index = 0; Index < FN_DMA_BUFFERS; Index++) {
    Entry = &Dwc->FnDmaBuffers[Index];
    if ((Entry->Host == 0) || ((UINTN)Buffer < Entry->Host)) {
      continue;
    }

    Offset = (UINTN)Buffer - Entry->Host;
    if ((Offset < Entry->Size) && (Length <= Entry->Size - Offset)) {
      *Device = Entry->Device + Offset;
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
EFI_STATUS
QueueTransfer (
  IN     DW_USB3                       *Dwc,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN     UINT16                        StreamId,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  )
{
  DW_USB3_FN_EP         *FnEp;
  UINTN                 Ep;
  EFI_TPL               OldTpl;
  EFI_STATUS            Status;
  UINTN                 Length;
  UINTN                 TrbLength;
  UINTN                 Tail;
  UINTN                 Bytes;
  BOOLEAN               UseBounce;
  EFI_PHYSICAL_ADDRESS  Device;
  VOID                  *Mapping;

  Ep   = PhysicalEp (EndpointIndex, Direction);
  FnEp = &Dwc->FnEp[Ep];
  if (!FnEp->Defined || (*BufferSize > FN_MAX_TRANSFER) || ((StreamId != 0) != FnEp->Streams) ||
      (StreamId > (1U << FN_SS_MAX_STREAMS)))
  {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (FnEp->Queued || FnEp->Preparing) {
    gBS->RestoreTPL (OldTpl);
    return EFI_NOT_READY;                        // one transfer per endpoint
  }

  FnEp->Preparing = TRUE;
  gBS->RestoreTPL (OldTpl);

  //
  // OUT: the controller writes whole packets. Whole packets go straight;
  // a short tail goes through the bounce buffer (Trb[1]). Truncating
  // instead left the tail for the next transfer and shifted SS writes.
  //
  Length    = *BufferSize;
  TrbLength = Length;
  Tail      = 0;
  UseBounce = FALSE;
  Device    = Dwc->FnEp[Ep].BounceDevice;
  Mapping   = NULL;
  Status    = EFI_SUCCESS;
  if (!EP_IS_IN (Ep) && ((Length == 0) || ((Length % FnEp->MaxPacket) != 0))) {
    if (ALIGN_VALUE (MAX (Length, 1), FnEp->MaxPacket) <= FN_BOUNCE_SIZE) {
      UseBounce = TRUE;
      TrbLength = ALIGN_VALUE (MAX (Length, 1), FnEp->MaxPacket);
    } else {
      ASSERT (FnEp->MaxPacket <= FN_BOUNCE_SIZE);
      Tail      = Length % FnEp->MaxPacket;
      TrbLength = Length - Tail;
    }
  }

  if (!UseBounce && (TrbLength != 0) && DmaBufferAddress (Dwc, Buffer, TrbLength, &Device)) {
    // AllocateTransferBuffer memory: uncached, mapped already
  } else if (!UseBounce && (TrbLength != 0)) {
    Bytes  = TrbLength;
    Status = DmaMap (
               EP_IS_IN (Ep) ? MapOperationBusMasterRead : MapOperationBusMasterWrite,
               Buffer,
               &Bytes,
               &Device,
               &Mapping
               );
    if (!EFI_ERROR (Status) && (Bytes < TrbLength)) {
      DmaUnmap (Mapping);
      Status = EFI_OUT_OF_RESOURCES;
    }
  }

  OldTpl          = gBS->RaiseTPL (TPL_NOTIFY);
  FnEp->Preparing = FALSE;
  if (!EFI_ERROR (Status)) {
    FnEp->Buffer    = Buffer;
    FnEp->Length    = Length;
    FnEp->TrbLength  = (UINT32)TrbLength;
    FnEp->TailLength = (UINT32)Tail;
    FnEp->Device     = Device;
    FnEp->Mapping   = Mapping;
    FnEp->UseBounce = UseBounce;
    FnEp->StreamId  = StreamId;
    FnEp->Queued    = TRUE;
    if (Dwc->Running && FnEp->Enabled && !FnEp->Stalled) {
      Status = StartEp (Dwc, Ep);
      if (EFI_ERROR (Status)) {
        CompleteEp (Dwc, Ep, UsbTransferStatusAborted, 0, FALSE);
        Status = EFI_DEVICE_ERROR;
      }
    }
  }

  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
FnTransfer (
  IN     EFI_USBFN_IO_PROTOCOL         *This,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  )
{
  DW_USB3     *Dwc;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  if ((This == NULL) || (BufferSize == NULL) || ((*BufferSize != 0) && (Buffer == NULL)) ||
      (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx))
  {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return EFI_NOT_READY;
  }

  if (EndpointIndex == 0) {
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    Status = Ep0Transfer (Dwc, Direction, BufferSize, Buffer);
    gBS->RestoreTPL (OldTpl);
    return Status;
  }

  return QueueTransfer (Dwc, EndpointIndex, Direction, 0, BufferSize, Buffer);
}

//
// USBFN_IO_STREAMS_PROTOCOL
//

STATIC
EFI_STATUS
EFIAPI
FnGetStreams (
  IN  USBFN_IO_STREAMS_PROTOCOL     *This,
  IN  UINT8                         EndpointIndex,
  IN  EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  OUT UINT16                        *Streams
  )
{
  DW_USB3        *Dwc;
  DW_USB3_FN_EP  *FnEp;

  if ((This == NULL) || (Streams == NULL) || (EndpointIndex == 0) || (EndpointIndex > 15) ||
      (Direction > EfiUsbEndpointDirectionDeviceTx))
  {
    return EFI_INVALID_PARAMETER;
  }

  Dwc  = DW_USB3_FROM_STREAMS (This);
  FnEp = &Dwc->FnEp[PhysicalEp (EndpointIndex, Direction)];
  if (!FnEp->Defined) {
    return EFI_INVALID_PARAMETER;
  }

  *Streams = (FnEp->Enabled && FnEp->Streams) ? (UINT16)(1U << FN_SS_MAX_STREAMS) : 0;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnStreamTransfer (
  IN     USBFN_IO_STREAMS_PROTOCOL     *This,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN     UINT16                        StreamId,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  )
{
  DW_USB3  *Dwc;

  if ((This == NULL) || (BufferSize == NULL) || ((*BufferSize != 0) && (Buffer == NULL)) ||
      (EndpointIndex == 0) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx) ||
      (StreamId == 0))
  {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_STREAMS (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return EFI_NOT_READY;
  }

  return QueueTransfer (Dwc, EndpointIndex, Direction, StreamId, BufferSize, Buffer);
}

STATIC
EFI_STATUS
EFIAPI
FnGetMaxTransferSize (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  OUT UINTN                  *MaxTransferSize
  )
{
  if ((This == NULL) || (MaxTransferSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *MaxTransferSize = FN_MAX_TRANSFER;
  return EFI_SUCCESS;
}

/**
  Page-aligned, cached: DmaMap then needs no bounce for it. The page in
  front of the buffer records the allocation size.
**/
STATIC
EFI_STATUS
EFIAPI
FnAllocateTransferBuffer (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  IN  UINTN                  Size,
  OUT VOID                   **Buffer
  )
{
  DW_USB3             *Dwc;
  DW_USB3_DMA_BUFFER  *Entry;
  UINTN               Index;
  UINTN               Pages;
  UINTN               *Base;
  VOID                *Host;
  UINTN               Bytes;
  EFI_STATUS          Status;

  if ((This == NULL) || (Buffer == NULL) || (Size == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Uncached, mapped once as a common buffer: transfers in it need no
  // cache maintenance (a 1 MiB clean by address costs more than a tenth
  // of its SuperSpeed transfer time). Clients move data through it rather
  // than compute on it.
  //
  Dwc   = DW_USB3_FROM_USBFN (This);
  Entry = NULL;
  for (Index = 0; Index < FN_DMA_BUFFERS; Index++) {
    if (Dwc->FnDmaBuffers[Index].Host == 0) {
      Entry = &Dwc->FnDmaBuffers[Index];
      break;
    }
  }

  if ((Entry != NULL) && !EFI_ERROR (DmaAllocateBuffer (EfiBootServicesData, EFI_SIZE_TO_PAGES (Size), &Host))) {
    Bytes  = EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (Size));
    Status = DmaMap (MapOperationBusMasterCommonBuffer, Host, &Bytes, &Entry->Device, &Entry->Mapping);
    if (!EFI_ERROR (Status) && (Bytes == EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (Size)))) {
      Entry->Host = (UINTN)Host;
      Entry->Size = Bytes;
      *Buffer     = Host;
      return EFI_SUCCESS;
    }

    if (!EFI_ERROR (Status)) {
      DmaUnmap (Entry->Mapping);
    }

    DmaFreeBuffer (EFI_SIZE_TO_PAGES (Size), Host);
  }

  Pages = EFI_SIZE_TO_PAGES (Size) + 1;
  Base  = AllocatePages (Pages);
  if (Base == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *Base   = Pages;
  *Buffer = (UINT8 *)Base + EFI_PAGE_SIZE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnFreeTransferBuffer (
  IN EFI_USBFN_IO_PROTOCOL  *This,
  IN VOID                   *Buffer
  )
{
  DW_USB3             *Dwc;
  DW_USB3_DMA_BUFFER  *Entry;
  UINTN               Index;
  UINTN               *Base;

  if ((This == NULL) || (Buffer == NULL) || (((UINTN)Buffer & EFI_PAGE_MASK) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  for (Index = 0; Index < FN_DMA_BUFFERS; Index++) {
    Entry = &Dwc->FnDmaBuffers[Index];
    if (Entry->Host == (UINTN)Buffer) {
      DmaUnmap (Entry->Mapping);
      DmaFreeBuffer (EFI_SIZE_TO_PAGES (Entry->Size), Buffer);
      Entry->Host = 0;
      return EFI_SUCCESS;
    }
  }

  Base = (UINTN *)((UINT8 *)Buffer - EFI_PAGE_SIZE);
  FreePages (Base, *Base);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnStartController (
  IN EFI_USBFN_IO_PROTOCOL  *This
  )
{
  DW_USB3  *Dwc;
  UINTN    Ep;
  EFI_TPL  OldTpl;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc    = DW_USB3_FROM_USBFN (This);
  OldTpl = LockController (Dwc);
  if (Dwc->Owner != DwUsb3OwnerNone) {
    UnlockController (Dwc, OldTpl);
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: UsbFn: controller in use (%a)\n", (UINT64)Dwc->Base,
      (Dwc->Owner == DwUsb3OwnerUsbFn) ? "UsbFn client" : "USB_DEVICE_PROTOCOL"));
    return (Dwc->Owner == DwUsb3OwnerUsbFn) ? EFI_ALREADY_STARTED : EFI_ACCESS_DENIED;
  }

  for (Ep = 0; Ep < FN_EP_COUNT; Ep++) {
    Dwc->FnEp[Ep].Defined   = FALSE;
    Dwc->FnEp[Ep].Enabled   = FALSE;
    Dwc->FnEp[Ep].Stalled   = FALSE;
    Dwc->FnEp[Ep].Queued    = FALSE;
    Dwc->FnEp[Ep].Started   = FALSE;
    Dwc->FnEp[Ep].Preparing = FALSE;
  }

  Dwc->FnMsgHead   = 0;
  Dwc->FnMsgTail   = 0;
  Dwc->FnAttached  = FALSE;
  Dwc->FnSuspended = FALSE;
  Dwc->FnSpeed     = UsbBusSpeedUnknown;
  Dwc->Owner       = DwUsb3OwnerUsbFn;
  UnlockController (Dwc, OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnStopController (
  IN EFI_USBFN_IO_PROTOCOL  *This
  )
{
  DW_USB3  *Dwc;
  UINTN    Ep;
  EFI_TPL  OldTpl;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  if (Dwc->Owner != DwUsb3OwnerUsbFn) {
    return (Dwc->Owner == DwUsb3OwnerNone) ? EFI_SUCCESS : EFI_NOT_READY;
  }

  OldTpl = LockController (Dwc);
  DwUsb3GadgetStop (Dwc);                        // disconnects from the host
  for (Ep = EP1_OUT; Ep < FN_EP_COUNT; Ep++) {
    if (Dwc->FnEp[Ep].Queued) {
      AbortEp (Dwc, Ep, FALSE);
    }
  }

  Dwc->GadgetStarted    = FALSE;
  Dwc->Configured       = FALSE;
  Dwc->DeviceDescriptor = NULL;
  Dwc->Descriptors      = NULL;
  Dwc->FnMsgHead        = 0;
  Dwc->FnMsgTail        = 0;
  Dwc->Owner            = DwUsb3OwnerNone;
  UnlockController (Dwc, OldTpl);
  DEBUG ((DEBUG_INFO, "DwUsb3: 0x%lx: UsbFn client stopped\n", (UINT64)Dwc->Base));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnSetEndpointPolicy (
  IN EFI_USBFN_IO_PROTOCOL         *This,
  IN UINT8                         EndpointIndex,
  IN EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN EFI_USBFN_POLICY_TYPE         PolicyType,
  IN UINTN                         BufferSize,
  IN VOID                          *Buffer
  )
{
  DW_USB3  *Dwc;

  if ((This == NULL) || (Buffer == NULL) || (EndpointIndex == 0) || (EndpointIndex > 15) ||
      (Direction > EfiUsbEndpointDirectionDeviceTx))
  {
    return EFI_INVALID_PARAMETER;
  }

  Dwc = DW_USB3_FROM_USBFN (This);
  switch (PolicyType) {
    case EfiUsbPolicyZeroLengthTermination:
      if ((BufferSize != sizeof (BOOLEAN)) || (Direction != EfiUsbEndpointDirectionDeviceTx)) {
        return EFI_INVALID_PARAMETER;
      }

      Dwc->FnEp[PhysicalEp (EndpointIndex, Direction)].ZeroLength = *(BOOLEAN *)Buffer;
      return EFI_SUCCESS;

    default:
      return EFI_UNSUPPORTED;                    // the others are read-only
  }
}

STATIC
EFI_STATUS
EFIAPI
FnGetEndpointPolicy (
  IN     EFI_USBFN_IO_PROTOCOL         *This,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN     EFI_USBFN_POLICY_TYPE         PolicyType,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  )
{
  DW_USB3  *Dwc;
  UINTN    Size;

  if ((This == NULL) || (BufferSize == NULL) || (Buffer == NULL) || (EndpointIndex == 0) ||
      (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx))
  {
    return EFI_INVALID_PARAMETER;
  }

  Dwc  = DW_USB3_FROM_USBFN (This);
  Size = (PolicyType == EfiUsbPolicyMaxTransactionSize) ? sizeof (UINT32) : sizeof (BOOLEAN);
  if ((PolicyType == EfiUsbPolicyUndefined) || (PolicyType > EfiUsbPolicyZeroLengthTermination)) {
    return EFI_UNSUPPORTED;
  }

  if (*BufferSize < Size) {
    *BufferSize = Size;
    return EFI_BUFFER_TOO_SMALL;
  }

  *BufferSize = Size;
  switch (PolicyType) {
    case EfiUsbPolicyMaxTransactionSize:
      *(UINT32 *)Buffer = FN_MAX_TRANSFER;
      break;
    case EfiUsbPolicyZeroLengthTerminationSupport:
      *(BOOLEAN *)Buffer = (Direction == EfiUsbEndpointDirectionDeviceTx);
      break;
    default:
      *(BOOLEAN *)Buffer = Dwc->FnEp[PhysicalEp (EndpointIndex, Direction)].ZeroLength;
      break;
  }

  return EFI_SUCCESS;
}

STATIC CONST EFI_USBFN_IO_PROTOCOL  mUsbFnIoTemplate = {
  EFI_USBFN_IO_PROTOCOL_REVISION,
  FnDetectPort,
  FnConfigureEnableEndpoints,
  FnGetEndpointMaxPacketSize,
  FnGetDeviceInfo,
  FnGetVendorIdProductId,
  FnAbortTransfer,
  FnGetEndpointStallState,
  FnSetEndpointStallState,
  FnEventHandler,
  FnTransfer,
  FnGetMaxTransferSize,
  FnAllocateTransferBuffer,
  FnFreeTransferBuffer,
  FnStartController,
  FnStopController,
  FnSetEndpointPolicy,
  FnGetEndpointPolicy
};

STATIC CONST USBFN_IO_STREAMS_PROTOCOL  mFnStreamsTemplate = {
  USBFN_IO_STREAMS_PROTOCOL_REVISION,
  NULL,
  FnGetStreams,
  FnStreamTransfer
};

EFI_STATUS
DwUsb3FnInstall (
  IN     DW_USB3     *Dwc,
  IN OUT EFI_HANDLE  *Handle
  )
{
  DWC3_TRB              *Trbs;
  EFI_PHYSICAL_ADDRESS  TrbsDevice;
  UINT8                 *Bounce;
  EFI_PHYSICAL_ADDRESS  BounceDevice;
  UINTN                 Ep;
  DW_USB3_FN_PATH       *Path;
  EFI_STATUS            Status;

  //
  // Everything up front: SetEndpointPolicy may come before StartController.
  //
  Dwc->FnEp     = AllocateZeroPool (FN_EP_COUNT * sizeof (DW_USB3_FN_EP));
  Dwc->FnMsg    = AllocateZeroPool (FN_MSG_QUEUE_SIZE * sizeof (DW_USB3_FN_MSG));
  Dwc->FnConfig = AllocateZeroPool (FN_CONFIG_SIZE);
  Dwc->FnConfigSs = AllocateZeroPool (FN_CONFIG_SIZE);
  Trbs          = AllocateDma (FN_EP_COUNT * 2 * sizeof (DWC3_TRB), &TrbsDevice);
  Bounce        = AllocateDma (FN_EP_COUNT * FN_BOUNCE_SIZE, &BounceDevice);
  if ((Dwc->FnEp == NULL) || (Dwc->FnMsg == NULL) || (Dwc->FnConfig == NULL) || (Dwc->FnConfigSs == NULL) ||
      (Trbs == NULL) || (Bounce == NULL))
  {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Ep = 0; Ep < FN_EP_COUNT; Ep++) {
    Dwc->FnEp[Ep].Trb          = &Trbs[Ep * 2];
    Dwc->FnEp[Ep].TrbDevice    = TrbsDevice + Ep * 2 * sizeof (DWC3_TRB);
    Dwc->FnEp[Ep].Bounce       = Bounce + Ep * FN_BOUNCE_SIZE;
    Dwc->FnEp[Ep].BounceDevice = BounceDevice + Ep * FN_BOUNCE_SIZE;
    Dwc->FnEp[Ep].MaxPacket    = 512;
  }

  ((USB_CONFIG_DESCRIPTOR *)Dwc->FnConfig)->TotalLength = sizeof (USB_CONFIG_DESCRIPTOR);
  //
  // Device path VenHw (driver GUID, MMIO base): tells the controllers
  // apart in a UI.
  //
  Path = AllocateCopyPool (sizeof (*Path), &mFnPathTemplate);
  if (Path == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyGuid (&Path->Vendor.Guid, &gEfiCallerIdGuid);
  Path->BaseAddress = Dwc->Base;

  CopyMem (&Dwc->UsbFnIo, &mUsbFnIoTemplate, sizeof (Dwc->UsbFnIo));
  CopyMem (&Dwc->FnStreams, &mFnStreamsTemplate, sizeof (Dwc->FnStreams));
  Dwc->FnStreams.UsbFnIo = &Dwc->UsbFnIo;
  Status                 = gBS->InstallMultipleProtocolInterfaces (
                                  Handle,
                                  &gEfiUsbFunctionIoProtocolGuid,
                                  &Dwc->UsbFnIo,
                                  &gUsbFnIoStreamsProtocolGuid,
                                  &Dwc->FnStreams,
                                  &gEfiDevicePathProtocolGuid,
                                  Path,
                                  NULL
                                  );
  if (!EFI_ERROR (Status)) {
    Dwc->UsbFnHandle = *Handle;
  }

  return Status;
}
