/** @file
  DWC3 peripheral side: EmbeddedPkg USB_DEVICE_PROTOCOL for Fastboot (one
  bulk IN / OUT pair, high speed). EP0 follows Linux dwc3 ep0.c. Bulk OUT
  runs a ring of max-packet TRBs, so no transfer waits for a short packet
  the host never sends.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "DwUsb3Dxe.h"

DW_USB3  *mDwUsb3Gadget;

#define EP0_BUFFER_SIZE  512
#define CMD_TIMEOUT_US   10000

#define USB_DESC_TYPE_BOS        0x0F        // USB 3.2 9.6.2
#define USB_REQ_SET_SEL          0x30        // USB 3.2 9.4.12
#define USB_REQ_SET_ISOCH_DELAY  0x31        // USB 3.2 9.4.11

//
// BOS of a SuperSpeed connection (USB 3.2 9.6.2): USB 2.0 extension (no
// LPM), SuperSpeed USB device capability (full, high, SuperSpeed; U1 /
// U2 exit latencies of 1 us / 500 us, the host may not enable them).
//
STATIC CONST UINT8  mBos[] = {
  5,  USB_DESC_TYPE_BOS, 22, 0, 2,
  7,  0x10,              0x02, 0, 0, 0, 0,
  10, 0x10,              0x03, 0, 0x0E, 0x00, 0x01, 0x01, 0xF4, 0x01
};

/**
  @retval TRUE  Connected at SuperSpeed (DSTS.CONNECTSPD 4, or 5 for
                SuperSpeed Plus on DWC_usb31).
**/
BOOLEAN
SuperSpeed (
  IN DW_USB3  *Dwc
  )
{
  return (MmioRead32 (Dwc->Base + DWC3_DSTS) & DSTS_CONNECTSPD) >= 4;
}

EFI_STATUS
EpCommand (
  IN  DW_USB3  *Dwc,
  IN  UINTN    Ep,
  IN  UINT32   Command,
  IN  UINT32   Par0,
  IN  UINT32   Par1,
  IN  UINT32   Par2,
  OUT UINT32   *Result OPTIONAL
  )
{
  UINTN   Us;
  UINT32  Reg;

  MmioWrite32 (Dwc->Base + DWC3_DEPCMDPAR2 (Ep), Par2);
  MmioWrite32 (Dwc->Base + DWC3_DEPCMDPAR1 (Ep), Par1);
  MmioWrite32 (Dwc->Base + DWC3_DEPCMDPAR0 (Ep), Par0);
  MmioWrite32 (Dwc->Base + DWC3_DEPCMD (Ep), Command | DEPCMD_CMDACT);
  for (Us = 0; ; Us++) {
    Reg = MmioRead32 (Dwc->Base + DWC3_DEPCMD (Ep));
    if ((Reg & DEPCMD_CMDACT) == 0) {
      break;
    }

    if (Us >= CMD_TIMEOUT_US) {
      DEBUG ((DEBUG_ERROR, "DwUsb3: EP%u command 0x%x timeout\n", Ep, Command));
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (1);
  }

  if (Result != NULL) {
    *Result = Reg;
  }

  if (DEPCMD_STATUS (Reg) != 0) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: EP%u command 0x%x status %u\n", Ep, Command, DEPCMD_STATUS (Reg)));
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
StartTransfer (
  IN  DW_USB3               *Dwc,
  IN  UINTN                 Ep,
  IN  EFI_PHYSICAL_ADDRESS  Trb,
  OUT UINT32                *Resource OPTIONAL
  )
{
  return StartStreamTransfer (Dwc, Ep, Trb, 0, Resource);
}

/**
  START_TRANSFER; StreamId: of a stream capable bulk endpoint (the TRBs
  carry it too), 0 otherwise.
**/
EFI_STATUS
StartStreamTransfer (
  IN  DW_USB3               *Dwc,
  IN  UINTN                 Ep,
  IN  EFI_PHYSICAL_ADDRESS  Trb,
  IN  UINT16                StreamId,
  OUT UINT32                *Resource OPTIONAL
  )
{
  EFI_STATUS  Status;
  UINT32      Reg;

  MemoryFence ();
  Status = EpCommand (Dwc, Ep, DEPCMD_STARTTRANSFER | DEPCMD_PARAM (StreamId), (UINT32)RShiftU64 (Trb, 32), (UINT32)Trb, 0, &Reg);
  if (!EFI_ERROR (Status) && (Resource != NULL)) {
    *Resource = DEPCMD_GET_RSC_IDX (Reg);
  }

  return Status;
}

VOID
EndTransfer (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Resource
  )
{
  EpCommand (Dwc, Ep, DEPCMD_ENDTRANSFER | DEPCMD_HIPRI_FORCERM | DEPCMD_PARAM (Resource), 0, 0, 0, NULL);
  MicroSecondDelay (1000);
}

VOID *
AllocateDma (
  IN  UINTN                 Size,
  OUT EFI_PHYSICAL_ADDRESS  *Device
  )
{
  VOID   *Buffer;
  VOID   *Mapping;
  UINTN  Bytes;
  UINTN  Pages;

  Pages = EFI_SIZE_TO_PAGES (Size);
  if (EFI_ERROR (DmaAllocateBuffer (EfiBootServicesData, Pages, &Buffer))) {
    return NULL;
  }

  Bytes = EFI_PAGES_TO_SIZE (Pages);
  if (EFI_ERROR (DmaMap (MapOperationBusMasterCommonBuffer, Buffer, &Bytes, Device, &Mapping))) {
    DmaFreeBuffer (Pages, Buffer);
    return NULL;
  }

  ZeroMem (Buffer, Bytes);
  return Buffer;
}

VOID
FillTrb (
  OUT DWC3_TRB              *Trb,
  IN  EFI_PHYSICAL_ADDRESS  Buffer,
  IN  UINT32                Length,
  IN  UINT32                Ctrl
  )
{
  Trb->BufferLo = (UINT32)Buffer;
  Trb->BufferHi = (UINT32)RShiftU64 (Buffer, 32);
  Trb->Size     = Length & TRB_SIZE_MASK;
  MemoryFence ();
  Trb->Ctrl = Ctrl | TRB_CTRL_HWO;
}

//
// EP0
//
VOID
Ep0StartTrb (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Length,
  IN UINT32   TrbControl
  )
{
  FillTrb (
    Dwc->Ep0Trb,
    Dwc->Ep0BufferDevice,
    Length,
    TRB_CTRL_TRBCTL (TrbControl) | TRB_CTRL_LST | TRB_CTRL_IOC | TRB_CTRL_ISP_IMI
    );
  StartTransfer (Dwc, Ep, Dwc->Ep0TrbDevice, NULL);
}

STATIC
VOID
Ep0StartSetup (
  IN DW_USB3  *Dwc
  )
{
  Dwc->Ep0State = Ep0Setup;
  Ep0StartTrb (Dwc, EP0_OUT, 8, TRBCTL_CONTROL_SETUP);
}

VOID
Ep0Stall (
  IN DW_USB3  *Dwc
  )
{
  EpCommand (Dwc, EP0_OUT, DEPCMD_SETSTALL, 0, 0, 0, NULL);
  Ep0StartSetup (Dwc);
}

EFI_STATUS
ConfigureEndpoint (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Type,
  IN UINT32   MaxPacket,
  IN UINT32   Action,
  IN BOOLEAN  Streams
  )
{
  UINT32  Par0;
  UINT32  Par1;

  Par0 = DEPCFG_EP_TYPE (Type) | DEPCFG_MAX_PACKET (MaxPacket) | Action;
  if ((Ep & 1) != 0) {
    Par0 |= DEPCFG_FIFO_NUMBER (Ep >> 1);       // IN endpoints: TX FIFO n
  }

  if ((Type == USB_ENDPOINT_BULK) && (MaxPacket == 1024)) {
    Par0 |= DEPCFG_BURST (FN_SS_MAX_BURST);     // SuperSpeed: as the companion says
  }

  Par1 = DEPCFG_XFER_COMPLETE_EN | DEPCFG_EP_NUMBER (Ep) |
         ((Type == USB_ENDPOINT_CONTROL) ? DEPCFG_XFER_NOT_READY_EN : DEPCFG_XFER_IN_PROGRESS_EN);
  if (Streams) {
    Par1 |= DEPCFG_STREAM_CAPABLE | DEPCFG_STREAM_EVENT_EN;
  }

  return EpCommand (Dwc, Ep, DEPCMD_SETEPCONFIG, Par0, Par1, 0, NULL);
}

/**
  SET_CONFIGURATION 1: bulk endpoints 1 IN / 1 OUT, OUT ring armed.
**/
STATIC
EFI_STATUS
ConfigureBulk (
  IN DW_USB3  *Dwc
  )
{
  UINTN       Index;
  EFI_STATUS  Status;

  if (Dwc->Configured) {
    return EFI_SUCCESS;
  }

  Status = EpCommand (Dwc, EP0_OUT, DEPCMD_DEPSTARTCFG | DEPCMD_PARAM (2), 0, 0, 0, NULL);
  if (!EFI_ERROR (Status)) {
    Status = ConfigureEndpoint (Dwc, EP1_OUT, USB_ENDPOINT_BULK, BULK_MAX_PACKET, DEPCFG_ACTION_INIT, FALSE);
  }

  if (!EFI_ERROR (Status)) {
    Status = ConfigureEndpoint (Dwc, EP1_IN, USB_ENDPOINT_BULK, BULK_MAX_PACKET, DEPCFG_ACTION_INIT, FALSE);
  }

  if (!EFI_ERROR (Status)) {
    Status = EpCommand (Dwc, EP1_OUT, DEPCMD_SETTRANSFRESOURCE, 1, 0, 0, NULL);
  }

  if (!EFI_ERROR (Status)) {
    Status = EpCommand (Dwc, EP1_IN, DEPCMD_SETTRANSFRESOURCE, 1, 0, 0, NULL);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioOr32 (Dwc->Base + DWC3_DALEPENA, BIT2 | BIT3);

  //
  // CSP (continue on short packet): without it a short packet ends the
  // ring transfer and the endpoint NAKs from then on (Linux dwc3 always
  // sets it on OUT TRBs).
  //
  for (Index = 0; Index < RX_TRB_COUNT; Index++) {
    FillTrb (
      &Dwc->RxTrbs[Index],
      Dwc->RxBuffersDevice + Index * BULK_MAX_PACKET,
      BULK_MAX_PACKET,
      TRB_CTRL_TRBCTL (TRBCTL_NORMAL) | TRB_CTRL_IOC | TRB_CTRL_ISP_IMI | TRB_CTRL_CSP
      );
  }

  FillTrb (&Dwc->RxTrbs[RX_TRB_COUNT], Dwc->RxTrbsDevice, 0, TRB_CTRL_TRBCTL (TRBCTL_LINK_TRB));
  Dwc->RxNext = 0;
  Status      = StartTransfer (Dwc, EP1_OUT, Dwc->RxTrbsDevice, &Dwc->RxResource);
  if (!EFI_ERROR (Status)) {
    Dwc->Configured = TRUE;
    Dwc->TxBusy     = FALSE;
  }

  DEBUG ((DEBUG_INFO, "DwUsb3: configured: %r\n", Status));
  return Status;
}

STATIC
VOID
Unconfigure (
  IN DW_USB3  *Dwc
  )
{
  if (Dwc->Owner == DwUsb3OwnerUsbFn) {
    DwUsb3FnUnconfigure (Dwc);                   // also aborts transfers queued before SET_CONFIGURATION
    return;
  }

  if (!Dwc->Configured) {
    return;
  }

  EndTransfer (Dwc, EP1_OUT, Dwc->RxResource);
  if (Dwc->TxBusy) {
    EndTransfer (Dwc, EP1_IN, Dwc->TxResource);
  }

  MmioAnd32 (Dwc->Base + DWC3_DALEPENA, ~(UINT32)(BIT2 | BIT3));
  Dwc->Configured = FALSE;
  Dwc->TxBusy     = FALSE;
  Dwc->TxDone     = FALSE;
  Dwc->RxPending  = FALSE;
}

/**
  @return Bytes of the IN data stage put in Ep0Buffer, or -1 to stall.
**/
STATIC
INTN
StandardRequest (
  IN DW_USB3             *Dwc,
  IN USB_DEVICE_REQUEST  *Request
  )
{
  UINT8                  Type;
  UINT8                  Index;
  UINT8                  *Buffer;
  USB_CONFIG_DESCRIPTOR  *Config;
  UINTN                  Ep;

  Buffer = Dwc->Ep0Buffer;
  switch (Request->Request) {
    case USB_REQ_GET_DESCRIPTOR:
      Type  = (UINT8)(Request->Value >> 8);
      Index = (UINT8)Request->Value;
      if (Type == USB_DESC_TYPE_DEVICE) {
        CopyMem (Buffer, Dwc->DeviceDescriptor, sizeof (USB_DEVICE_DESCRIPTOR));
        if (SuperSpeed (Dwc)) {
          ((USB_DEVICE_DESCRIPTOR *)Buffer)->BcdUSB         = 0x0300;
          ((USB_DEVICE_DESCRIPTOR *)Buffer)->MaxPacketSize0 = 9;     // 2^9 = 512
        }

        return sizeof (USB_DEVICE_DESCRIPTOR);
      }

      if ((Type == USB_DESC_TYPE_BOS) && SuperSpeed (Dwc)) {
        CopyMem (Buffer, mBos, sizeof (mBos));
        return sizeof (mBos);
      }

      if ((Type == USB_DESC_TYPE_CONFIG) && (Index < Dwc->DeviceDescriptor->NumConfigurations)) {
        Config = Dwc->Descriptors[Index];
        if (SuperSpeed (Dwc) && (Dwc->Owner == DwUsb3OwnerUsbFn)) {
          Config = (USB_CONFIG_DESCRIPTOR *)Dwc->FnConfigSs;
        }

        if (Config->TotalLength > EP0_BUFFER_SIZE) {
          return -1;
        }

        CopyMem (Buffer, Config, Config->TotalLength);
        return Config->TotalLength;
      }

      if (Type == 0x06) {                    // DEVICE_QUALIFIER (USB 2.0 9.6.2)
        Buffer[0] = 10;
        Buffer[1] = 0x06;
        CopyMem (&Buffer[2], &Dwc->DeviceDescriptor->BcdUSB, 2);
        Buffer[4] = Dwc->DeviceDescriptor->DeviceClass;
        Buffer[5] = Dwc->DeviceDescriptor->DeviceSubClass;
        Buffer[6] = Dwc->DeviceDescriptor->DeviceProtocol;
        Buffer[7] = Dwc->DeviceDescriptor->MaxPacketSize0;
        Buffer[8] = Dwc->DeviceDescriptor->NumConfigurations;
        Buffer[9] = 0;
        return 10;
      }

      return -1;                             // strings, BOS, other speed: none

    case USB_REQ_SET_ADDRESS:
      //
      // The address goes in before the status stage (DWC3 programming
      // model): the controller applies it after the status handshake.
      //
      MmioWrite32 (
        Dwc->Base + DWC3_DCFG,
        (MmioRead32 (Dwc->Base + DWC3_DCFG) & ~DCFG_DEVADDR_MASK) | DCFG_DEVADDR (Request->Value & 0x7F)
        );
      return 0;

    case USB_REQ_SET_CONFIG:
      if ((Request->Value & 0xFF) == 0) {
        Unconfigure (Dwc);
        return 0;
      }

      if (Dwc->Owner == DwUsb3OwnerUsbFn) {
        if ((Request->Value & 0xFF) != ((USB_CONFIG_DESCRIPTOR *)Dwc->FnConfig)->ConfigurationValue) {
          return -1;
        }

        return EFI_ERROR (DwUsb3FnConfigure (Dwc)) ? -1 : 0;
      }

      return EFI_ERROR (ConfigureBulk (Dwc)) ? -1 : 0;

    case USB_REQ_GET_CONFIG:
      Buffer[0] = Dwc->Configured ? 1 : 0;
      if (Dwc->Configured && (Dwc->Owner == DwUsb3OwnerUsbFn)) {
        Buffer[0] = ((USB_CONFIG_DESCRIPTOR *)Dwc->FnConfig)->ConfigurationValue;
      }

      return 1;

    case USB_REQ_GET_STATUS:
      Ep        = ((Request->Index & 0x0F) << 1) | ((Request->Index & 0x80) ? 1 : 0);
      Buffer[0] = ((Request->RequestType & 0x1F) == USB_TARGET_DEVICE) ? 1 : 0;   // self powered
      if (((Request->RequestType & 0x1F) == USB_TARGET_ENDPOINT) && (Dwc->Owner == DwUsb3OwnerUsbFn)) {
        Buffer[0] = DwUsb3FnHalted (Dwc, Ep) ? 1 : 0;
      }

      Buffer[1] = 0;
      return 2;

    case USB_REQ_CLEAR_FEATURE:
    case USB_REQ_SET_FEATURE:
      if (((Request->RequestType & 0x1F) == USB_TARGET_ENDPOINT) && (Request->Value == USB_FEATURE_ENDPOINT_HALT)) {
        Ep = ((Request->Index & 0x0F) << 1) | ((Request->Index & 0x80) ? 1 : 0);
        if ((Dwc->Owner == DwUsb3OwnerUsbFn) && (Ep > EP0_IN)) {
          DwUsb3FnHostHalt (Dwc, Ep, Request->Request == USB_REQ_SET_FEATURE);
        } else if ((Ep == EP1_OUT) || (Ep == EP1_IN)) {
          EpCommand (Dwc, Ep, (Request->Request == USB_REQ_SET_FEATURE) ? DEPCMD_SETSTALL : DEPCMD_CLEARSTALL, 0, 0, 0, NULL);
        }
      }

      return 0;                              // remote wakeup, U1/U2: accepted, unused

    case USB_REQ_SET_INTERFACE:
      return 0;                              // UsbFnIo: DwUsb3FnForwardSetup

    case USB_REQ_SET_SEL:                    // U1 / U2 exit latencies (6-byte OUT stage): not used
    case USB_REQ_SET_ISOCH_DELAY:
      return 0;

    case USB_REQ_GET_INTERFACE:
      if (Dwc->Owner == DwUsb3OwnerUsbFn) {
        return DwUsb3FnGetInterface (Dwc, Request->Index, Buffer);
      }

      Buffer[0] = 0;
      return 1;

    default:
      return -1;
  }
}

STATIC
VOID
Ep0HandleSetup (
  IN DW_USB3  *Dwc
  )
{
  USB_DEVICE_REQUEST  Request;
  INTN                    Length;

  CopyMem (&Request, Dwc->Ep0Buffer, sizeof (Request));
  Dwc->Ep0DataIn     = (Request.RequestType & USB_ENDPOINT_DIR_IN) != 0;
  Dwc->Ep0ClientData = FALSE;
  if (Dwc->Owner == DwUsb3OwnerUsbFn) {
    if (DwUsb3FnForwardSetup (Dwc, &Request)) {
      return;
    }

    Length = StandardRequest (Dwc, &Request);
  } else if (((Request.RequestType & 0x60) != 0) ||    // class / vendor: none
             ((Request.Length != 0) && !Dwc->Ep0DataIn)) // no OUT data stages either
  {
    Length = -1;
  } else {
    Length = StandardRequest (Dwc, &Request);
  }

  if (Length < 0) {
    DEBUG ((DEBUG_VERBOSE, "DwUsb3: stall %02x %02x %04x %04x %04x\n", Request.RequestType, Request.Request,
      Request.Value, Request.Index, Request.Length));
    Ep0Stall (Dwc);
    return;
  }

  if (Request.Length == 0) {
    Dwc->Ep0ThreeStage = FALSE;
    Dwc->Ep0State      = Ep0WaitStatus;
    return;
  }

  Dwc->Ep0ThreeStage = TRUE;
  Dwc->Ep0State      = Ep0Data;
  if (!Dwc->Ep0DataIn) {
    //
    // OUT data of a request the driver answers (SET_SEL): received in
    // whole max packets and dropped.
    //
    Ep0StartTrb (Dwc, EP0_OUT, SuperSpeed (Dwc) ? 512 : 64, TRBCTL_CONTROL_DATA);
    return;
  }

  Ep0StartTrb (Dwc, EP0_IN, (UINT32)MIN ((UINTN)Length, Request.Length), TRBCTL_CONTROL_DATA);
}

STATIC
VOID
Ep0Event (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Type,
  IN UINT32   EventStatus
  )
{
  if (Type == DEPEVT_XFERCOMPLETE) {
    switch (Dwc->Ep0State) {
      case Ep0Setup:
        Ep0HandleSetup (Dwc);
        break;
      case Ep0Data:
        Dwc->Ep0State = Ep0WaitStatus;
        if (Dwc->Ep0ClientData) {
          DwUsb3FnEp0DataDone (Dwc, *(volatile UINT32 *)&Dwc->Ep0Trb->Size & TRB_SIZE_MASK);
        }

        break;
      case Ep0Status:
        Ep0StartSetup (Dwc);
        break;
      default:
        break;
    }

    return;
  }

  if ((Type == DEPEVT_XFERNOTREADY) && ((EventStatus & 3) == DEPEVT_CONTROL_STATUS)) {
    if (Dwc->Ep0State == Ep0WaitStatus) {
      Dwc->Ep0State = Ep0Status;
      Ep0StartTrb (Dwc, Ep, 0, Dwc->Ep0ThreeStage ? TRBCTL_CONTROL_STATUS3 : TRBCTL_CONTROL_STATUS2);
    } else if (Dwc->Ep0State == Ep0WaitClient) {
      Dwc->Ep0StatusReady = TRUE;                // the client's answer starts it
    }
  }
}

/**
  Move completed OUT packets to the queue and re-arm their TRBs, at
  TPL_NOTIFY: the ring must not stay full while the client is busy, the
  controller then floods the event buffer (an XferInProgress per host
  retry, thousands between two drains).
**/
STATIC
VOID
RxHarvest (
  IN DW_USB3  *Dwc
  )
{
  DWC3_TRB  *Trb;
  UINT32    Length;
  VOID      *Data;
  UINTN     Tail;
  UINTN     Harvested;
  BOOLEAN   Rearmed;

  Rearmed        = FALSE;
  Dwc->RxPending = FALSE;
  //
  // At most one turn of the ring: under full-speed traffic the controller
  // refills the TRBs as fast as they are re-armed, an unbounded loop then
  // ran for 100+ ms and the event buffer overflowed meanwhile.
  //
  for (Harvested = 0; Harvested < RX_TRB_COUNT; Harvested++) {
    Trb = &Dwc->RxTrbs[Dwc->RxNext];
    if ((*(volatile UINT32 *)&Trb->Ctrl & TRB_CTRL_HWO) != 0) {
      break;
    }

    Length = BULK_MAX_PACKET - (*(volatile UINT32 *)&Trb->Size & TRB_SIZE_MASK);
    if (Length != 0) {
      Tail = (Dwc->RxQueueTail + 1) % RX_QUEUE_SIZE;
      Data = (Tail != Dwc->RxQueueHead) ? AllocatePool (Length) : NULL;
      if (Data == NULL) {
        Dwc->RxPending = TRUE;                   // queue full: retry once delivered
        break;
      }

      CopyMem (Data, Dwc->RxBuffers + Dwc->RxNext * BULK_MAX_PACKET, Length);
      Dwc->RxQueue[Dwc->RxQueueTail].Data   = Data;
      Dwc->RxQueue[Dwc->RxQueueTail].Length = Length;
      Dwc->RxQueueTail                      = Tail;
    }

    FillTrb (Trb, Dwc->RxBuffersDevice + Dwc->RxNext * BULK_MAX_PACKET, BULK_MAX_PACKET, Trb->Ctrl & ~TRB_CTRL_HWO);
    Dwc->RxNext = (Dwc->RxNext + 1) % RX_TRB_COUNT;
    Rearmed     = TRUE;
  }

  if (Harvested == RX_TRB_COUNT) {
    Dwc->RxPending = TRUE;                       // more may be waiting: next drain
  }

  if (Rearmed && Dwc->Configured) {
    MemoryFence ();
    EpCommand (Dwc, EP1_OUT, DEPCMD_UPDATETRANSFER | DEPCMD_PARAM (Dwc->RxResource), 0, 0, 0, NULL);
  }
}

/**
  Hand the queued OUT packets to the client, at TPL_CALLBACK at most.
**/
STATIC
VOID
RxDeliver (
  IN DW_USB3  *Dwc
  )
{
  EFI_TPL  OldTpl;
  VOID     *Data;
  UINT32   Length;

  for ( ; ;) {
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    if (Dwc->RxQueueHead == Dwc->RxQueueTail) {
      gBS->RestoreTPL (OldTpl);
      return;
    }

    Data             = Dwc->RxQueue[Dwc->RxQueueHead].Data;
    Length           = Dwc->RxQueue[Dwc->RxQueueHead].Length;
    Dwc->RxQueueHead = (Dwc->RxQueueHead + 1) % RX_QUEUE_SIZE;
    gBS->RestoreTPL (OldTpl);

    if (Dwc->RxCallback != NULL) {
      Dwc->RxCallback (Length, Data);            // the client frees it
    } else {
      FreePool (Data);
    }
  }
}

STATIC
VOID
DeviceEvent (
  IN DW_USB3  *Dwc,
  IN UINT32   Event
  )
{
  UINT32  Speed;
  UINT32  Mps0;

  switch (DEVT_TYPE (Event)) {
    case DEVT_DISCONNECT:
      DEBUG ((DEBUG_INFO, "DwUsb3: disconnected\n"));
      Unconfigure (Dwc);
      break;

    case DEVT_USBRST:
      Unconfigure (Dwc);
      MmioAnd32 (Dwc->Base + DWC3_DCFG, ~DCFG_DEVADDR_MASK);
      break;

    case DEVT_EVNTOVERFLOW:
      //
      // The controller does not come back from this (it keeps writing
      // overflow events): stop draining, Poll restarts it.
      //
      Dwc->Overflow = TRUE;
      break;

    case DEVT_CONNECTDONE:
      Speed = MmioRead32 (Dwc->Base + DWC3_DSTS) & DSTS_CONNECTSPD;
      Mps0  = (Speed >= 4) ? 512 : 64;
      ConfigureEndpoint (Dwc, EP0_OUT, USB_ENDPOINT_CONTROL, Mps0, DEPCFG_ACTION_MODIFY, FALSE);
      ConfigureEndpoint (Dwc, EP0_IN, USB_ENDPOINT_CONTROL, Mps0, DEPCFG_ACTION_MODIFY, FALSE);
      DEBUG ((DEBUG_INFO, "DwUsb3: connected, speed %u (%a)\n", Speed,
        (Speed == 0) ? "high" : (Speed == 1) ? "full" : (Speed >= 4) ? "super" : "?"));
      break;

    default:
      break;
  }

  if ((Dwc->Owner == DwUsb3OwnerUsbFn) && !Dwc->Overflow) {
    DwUsb3FnBusEvent (Dwc, Event);
  }
}

STATIC
VOID
GadgetDrainLocked (
  IN DW_USB3  *Dwc
  )
{
  UINT32   Count;
  UINT32   Event;
  UINTN    Ep;
  UINT32   Done;

  if (!Dwc->Running || Dwc->Overflow) {
    return;
  }

  //
  // Harvest the OUT ring once after the loop and return the events with one
  // GEVNTCOUNT write (as Linux does): per-event harvesting or writes
  // overflowed the event buffer.
  //
  Count = MmioRead32 (Dwc->Base + DWC3_GEVNTCOUNT) & GEVNTCOUNT_MASK;
  for (Done = 0; Done < Count; Done += 4) {
    Event            = *(volatile UINT32 *)((UINT8 *)Dwc->Events + Dwc->EventOffset);
    Dwc->EventOffset = (Dwc->EventOffset + 4) % EVENT_BUFFER_SIZE;

    if (EVENT_IS_DEVICE (Event)) {
      DeviceEvent (Dwc, Event);
      if (Dwc->Overflow) {
        break;
      }

      continue;
    }

    Ep = DEPEVT_EP (Event);
    if (Ep <= EP0_IN) {
      Ep0Event (Dwc, Ep, DEPEVT_TYPE (Event), DEPEVT_STATUS (Event));
    } else if (Dwc->Owner == DwUsb3OwnerUsbFn) {
      DwUsb3FnEpEvent (Dwc, Ep, Event);
    } else if (Ep == EP1_OUT) {
      Dwc->RxPending = TRUE;
    } else if ((Ep == EP1_IN) && (DEPEVT_TYPE (Event) == DEPEVT_XFERCOMPLETE) && Dwc->TxBusy) {
      Dwc->TxDone = TRUE;
    }
  }

  if (Count != 0) {
    MmioWrite32 (Dwc->Base + DWC3_GEVNTCOUNT, MIN (Done + 4, Count));
  }

  if (Dwc->Overflow) {
    return;
  }

  if (Dwc->RxPending && Dwc->Configured) {
    RxHarvest (Dwc);
  }
}

VOID
DwUsb3GadgetDrain (
  IN DW_USB3  *Dwc
  )
{
  EFI_TPL  OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!Dwc->InGadgetPoll) {
    Dwc->InGadgetPoll = TRUE;
    GadgetDrainLocked (Dwc);
    Dwc->InGadgetPoll = FALSE;
  }

  gBS->RestoreTPL (OldTpl);
}

VOID
DwUsb3GadgetPoll (
  IN DW_USB3  *Dwc
  )
{
  DwUsb3GadgetDrain (Dwc);
  if (Dwc->InDeliver) {
    return;
  }

  Dwc->InDeliver = TRUE;
  RxDeliver (Dwc);
  if (Dwc->RxPending) {
    DwUsb3GadgetDrain (Dwc);                     // the queue was full: harvest now
  }

  if (Dwc->TxDone) {
    Dwc->TxDone = FALSE;
    Dwc->TxBusy = FALSE;
    if (Dwc->TxCallback != NULL) {
      Dwc->TxCallback (1);
    }
  }

  Dwc->InDeliver = FALSE;
}

/**
  DCFG of an idle device controller: address 0, no LPM and the fastest speed
  the wiring has. A core soft reset does not clear DCFG, and the Windows
  function driver (ufxsynopsys) only offers SuperSpeed when it finds that
  speed here, so a high speed value would survive into the OS.
  DwUsb3GadgetStart () sets the speed of the firmware's own clients.
**/
STATIC
VOID
SetIdleDeviceConfig (
  IN DW_USB3  *Dwc
  )
{
  UINT32  Config;

  Config  = MmioRead32 (Dwc->Base + DWC3_DCFG) & ~(DCFG_SPEED_MASK | DCFG_DEVADDR_MASK | BIT22);
  Config |= ((Dwc->Usb3->Quirks & DW_USB3_QUIRK_USB2_ONLY) != 0) ? DCFG_SPEED_HS : DCFG_SPEED_SS;
  MmioWrite32 (Dwc->Base + DWC3_DCFG, Config);
}

/**
  Device role entered (core already reset, PRTCAPDIR = device): event
  buffer, EP0. Not running yet.
**/
EFI_STATUS
DwUsb3GadgetInit (
  IN DW_USB3  *Dwc
  )
{
  UINTN       Base;
  EFI_STATUS  Status;

  Base = Dwc->Base;
  if (Dwc->Events == NULL) {
    Dwc->Events    = AllocateDma (EVENT_BUFFER_SIZE, &Dwc->EventsDevice);
    Dwc->Ep0Trb    = AllocateDma (sizeof (DWC3_TRB), &Dwc->Ep0TrbDevice);
    Dwc->Ep0Buffer = AllocateDma (EP0_BUFFER_SIZE, &Dwc->Ep0BufferDevice);
    Dwc->RxTrbs    = AllocateDma ((RX_TRB_COUNT + 1) * sizeof (DWC3_TRB), &Dwc->RxTrbsDevice);
    Dwc->RxBuffers = AllocateDma (RX_TRB_COUNT * BULK_MAX_PACKET, &Dwc->RxBuffersDevice);
    Dwc->RxQueue   = AllocateZeroPool (RX_QUEUE_SIZE * sizeof (DW_USB3_RX_PACKET));
    Dwc->TxTrb     = AllocateDma (2 * sizeof (DWC3_TRB), &Dwc->TxTrbDevice);
    Dwc->TxBuffer  = AllocateDma (TX_BUFFER_SIZE, &Dwc->TxBufferDevice);
    if ((Dwc->Events == NULL) || (Dwc->Ep0Trb == NULL) || (Dwc->Ep0Buffer == NULL) || (Dwc->RxTrbs == NULL) ||
        (Dwc->RxBuffers == NULL) || (Dwc->RxQueue == NULL) || (Dwc->TxTrb == NULL) || (Dwc->TxBuffer == NULL))
    {
      Dwc->Events = NULL;
      return EFI_OUT_OF_RESOURCES;
    }
  }

  ZeroMem (Dwc->Events, EVENT_BUFFER_SIZE);
  Dwc->EventOffset = 0;
  Dwc->Configured  = FALSE;
  Dwc->TxBusy      = FALSE;
  Dwc->TxDone      = FALSE;
  Dwc->RxPending   = FALSE;
  Dwc->Running     = FALSE;
  Dwc->Overflow    = FALSE;

  SetIdleDeviceConfig (Dwc);

  MmioWrite32 (Base + DWC3_GEVNTADRLO, (UINT32)Dwc->EventsDevice);
  MmioWrite32 (Base + DWC3_GEVNTADRHI, (UINT32)RShiftU64 (Dwc->EventsDevice, 32));
  MmioWrite32 (Base + DWC3_GEVNTSIZ, EVENT_BUFFER_SIZE);
  MmioWrite32 (Base + DWC3_GEVNTCOUNT, MmioRead32 (Base + DWC3_GEVNTCOUNT) & GEVNTCOUNT_MASK);
  MmioWrite32 (Base + DWC3_DEVTEN, DEVTEN_DISCONNEVTEN | DEVTEN_USBRSTEN | DEVTEN_CONNECTDONEEN);

  Status = EpCommand (Dwc, EP0_OUT, DEPCMD_DEPSTARTCFG | DEPCMD_PARAM (0), 0, 0, 0, NULL);
  if (!EFI_ERROR (Status)) {
    Status = ConfigureEndpoint (Dwc, EP0_OUT, USB_ENDPOINT_CONTROL, 512, DEPCFG_ACTION_INIT, FALSE);
  }

  if (!EFI_ERROR (Status)) {
    Status = ConfigureEndpoint (Dwc, EP0_IN, USB_ENDPOINT_CONTROL, 512, DEPCFG_ACTION_INIT, FALSE);
  }

  if (!EFI_ERROR (Status)) {
    Status = EpCommand (Dwc, EP0_OUT, DEPCMD_SETTRANSFRESOURCE, 1, 0, 0, NULL);
  }

  if (!EFI_ERROR (Status)) {
    Status = EpCommand (Dwc, EP0_IN, DEPCMD_SETTRANSFRESOURCE, 1, 0, 0, NULL);
  }

  MmioWrite32 (Base + DWC3_DALEPENA, BIT0 | BIT1);
  return Status;
}

/**
  Connect: SETUP armed, RUN_STOP set (the PHY presents D+ pull-up).
**/
EFI_STATUS
DwUsb3GadgetStart (
  IN DW_USB3  *Dwc
  )
{
  if (Dwc->Running) {
    return EFI_SUCCESS;
  }

  if (Dwc->Owner == DwUsb3OwnerUsbFn) {
    MmioOr32 (Dwc->Base + DWC3_DEVTEN, DEVTEN_ULSTCNGEN);   // suspend / resume messages
    //
    // UsbFn clients get SuperSpeed (the driver derives the descriptors,
    // see DwUsb3UsbFn.c); the controller falls back to high speed without
    // a SuperSpeed link. Fastboot's descriptors are USB 2.0 only.
    //
    MmioWrite32 (
      Dwc->Base + DWC3_DCFG,
      (MmioRead32 (Dwc->Base + DWC3_DCFG) & ~(DCFG_SPEED_MASK | DCFG_NUMP_MASK)) | DCFG_SPEED_SS | DCFG_NUMP (16)
      );
  } else {
    MmioWrite32 (Dwc->Base + DWC3_DCFG, (MmioRead32 (Dwc->Base + DWC3_DCFG) & ~DCFG_SPEED_MASK) | DCFG_SPEED_HS);
  }

  Ep0StartSetup (Dwc);
  MmioOr32 (Dwc->Base + DWC3_DCTL, DCTL_RUN_STOP);
  Dwc->Running = TRUE;
  if (!((MmioRead32 (Dwc->Base + DWC3_DSTS) & DSTS_DEVCTRLHLT) == 0)) {
    MicroSecondDelay (1000);
  }

  DEBUG ((DEBUG_INFO, "DwUsb3: device running (DSTS 0x%x)\n", MmioRead32 (Dwc->Base + DWC3_DSTS)));
  return EFI_SUCCESS;
}

VOID
DwUsb3GadgetStop (
  IN DW_USB3  *Dwc
  )
{
  UINTN   Us;
  UINT32  Count;

  if (!Dwc->Running) {
    return;
  }

  if (Dwc->Owner == DwUsb3OwnerUsbFn) {
    DwUsb3FnDetach (Dwc);
  } else {
    Unconfigure (Dwc);
  }

  //
  // The controller halts only with an empty event buffer, so the stop's own
  // events are acknowledged unread (as Linux does). A GL3523 hub still
  // hides the SS disconnect from the host until its SCSI timeout.
  //
  MmioAnd32 (Dwc->Base + DWC3_DCTL, ~DCTL_RUN_STOP);
  for (Us = 0; ((MmioRead32 (Dwc->Base + DWC3_DSTS) & DSTS_DEVCTRLHLT) == 0) && (Us < 500 * 1000); Us += 10) {
    Count = MmioRead32 (Dwc->Base + DWC3_GEVNTCOUNT) & GEVNTCOUNT_MASK;
    if (Count != 0) {
      MmioWrite32 (Dwc->Base + DWC3_GEVNTCOUNT, Count);
      Dwc->EventOffset = (Dwc->EventOffset + Count) % EVENT_BUFFER_SIZE;
    }

    MicroSecondDelay (10);
  }

  if ((MmioRead32 (Dwc->Base + DWC3_DSTS) & DSTS_DEVCTRLHLT) == 0) {
    DEBUG ((DEBUG_WARN, "DwUsb3: 0x%lx: controller did not halt (DSTS 0x%x)\n", (UINT64)Dwc->Base, MmioRead32 (Dwc->Base + DWC3_DSTS)));
  }

  MmioWrite32 (Dwc->Base + DWC3_DEVTEN, 0);
  MmioWrite32 (Dwc->Base + DWC3_GEVNTSIZ, GEVNTSIZ_INTMASK);
  MmioWrite32 (Dwc->Base + DWC3_DALEPENA, 0);
  SetIdleDeviceConfig (Dwc);
  Dwc->Running = FALSE;

  while (Dwc->RxQueueHead != Dwc->RxQueueTail) {
    FreePool (Dwc->RxQueue[Dwc->RxQueueHead].Data);
    Dwc->RxQueueHead = (Dwc->RxQueueHead + 1) % RX_QUEUE_SIZE;
  }
}

//
// USB_DEVICE_PROTOCOL (one instance, see DwUsb3Dxe.c)
//
STATIC
EFI_STATUS
UsbDeviceStop (
  VOID
  )
{
  DW_USB3  *Dwc;
  EFI_TPL  OldTpl;
  UINTN    Index;

  Dwc = mDwUsb3Gadget;
  if ((Dwc == NULL) || (Dwc->Owner != DwUsb3OwnerUsbDevice)) {
    return EFI_NOT_STARTED;
  }

  OldTpl      = gBS->RaiseTPL (TPL_CALLBACK);
  Dwc->InPoll = TRUE;                            // keep the timers out, as the UsbFn calls do
  DwUsb3GadgetStop (Dwc);                        // disconnects from the host
  Dwc->GadgetStarted = FALSE;
  Dwc->Configured    = FALSE;
  Dwc->TxBusy        = FALSE;
  Dwc->Owner         = DwUsb3OwnerNone;
  Dwc->RxCallback    = NULL;
  Dwc->TxCallback    = NULL;
  if (Dwc->DeviceDescriptor != NULL) {
    for (Index = 0; Index < Dwc->DeviceDescriptor->NumConfigurations; Index++) {
      FreePool (Dwc->Descriptors[Index]);
    }

    FreePool (Dwc->DeviceDescriptor);
  }

  FreePool (Dwc->Descriptors);
  Dwc->DeviceDescriptor = NULL;
  Dwc->Descriptors      = NULL;
  Dwc->InPoll           = FALSE;
  gBS->RestoreTPL (OldTpl);
  DEBUG ((DEBUG_INFO, "DwUsb3: gadget stopped\n"));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
UsbDeviceStart (
  IN USB_DEVICE_DESCRIPTOR   *DeviceDescriptor,
  IN VOID                    **Descriptors,
  IN USB_DEVICE_RX_CALLBACK  RxCallback,
  IN USB_DEVICE_TX_CALLBACK  TxCallback
  )
{
  DW_USB3     *Dwc;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;
  VOID        **Copies;
  UINTN       Index;

  Dwc = mDwUsb3Gadget;
  if ((Dwc == NULL) || (DeviceDescriptor == NULL) || (Descriptors == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // One client at a time: EFI_USBFN_IO_PROTOCOL holds the controller from
  // StartController to StopController.
  //
  if (Dwc->Owner == DwUsb3OwnerUsbFn) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: USB_DEVICE_PROTOCOL: controller in use by an EFI_USBFN_IO_PROTOCOL client\n"));
    return EFI_ACCESS_DENIED;
  }

  UsbDeviceStop ();                              // a restart without Stop()

  //
  // Keep copies: callers may pass the array (or the descriptors) on their
  // stack (EmbeddedPkg FastbootTransportUsb does: &Responses).
  //
  Copies = AllocateZeroPool (DeviceDescriptor->NumConfigurations * sizeof (VOID *));
  if (Copies == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Index = 0; Index < DeviceDescriptor->NumConfigurations; Index++) {
    Copies[Index] = AllocateCopyPool (((USB_CONFIG_DESCRIPTOR *)Descriptors[Index])->TotalLength, Descriptors[Index]);
    if (Copies[Index] == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  }

  OldTpl                = gBS->RaiseTPL (TPL_CALLBACK);
  Dwc->DeviceDescriptor = AllocateCopyPool (sizeof (USB_DEVICE_DESCRIPTOR), DeviceDescriptor);
  Dwc->Descriptors      = Copies;
  Dwc->RxCallback       = RxCallback;
  Dwc->TxCallback       = TxCallback;
  Dwc->Owner            = DwUsb3OwnerUsbDevice;
  Dwc->GadgetStarted    = TRUE;
  Status                = EFI_SUCCESS;
  if (Dwc->Role == DwUsb3RoleDevice) {
    //
    // From a core reset: a previous client's stop left the event buffer and
    // the endpoints disabled.
    //
    Dwc->InPoll = TRUE;
    Status      = DwUsb3RestartDevice (Dwc);
    Dwc->InPoll = FALSE;
  }

  gBS->RestoreTPL (OldTpl);
  if (EFI_ERROR (Status)) {
    UsbDeviceStop ();                            // the controller is free for the next client
    DEBUG ((DEBUG_ERROR, "DwUsb3: gadget start: %r\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "DwUsb3: gadget started (role %u)\n", Dwc->Role));
  return Status;
}

STATIC
EFI_STATUS
UsbDeviceSend (
  IN       UINT8  EndpointIndex,
  IN       UINTN  Size,
  IN CONST VOID   *Buffer
  )
{
  DW_USB3  *Dwc;
  UINTN    Us;
  UINT32   Ctrl;

  Dwc = mDwUsb3Gadget;
  if ((Dwc == NULL) || (EndpointIndex != 1) || (Size > TX_BUFFER_SIZE) || ((Size != 0) && (Buffer == NULL))) {
    return EFI_INVALID_PARAMETER;
  }

  if (Dwc->Owner != DwUsb3OwnerUsbDevice) {
    return EFI_NOT_READY;
  }

  //
  // One IN transfer at a time: let the previous one finish (the caller is
  // not supposed to send again before TxCallback, Fastboot does anyway).
  //
  for (Us = 0; Dwc->TxBusy && !Dwc->InDeliver && (Us < 2000 * 1000); Us += 10) {
    DwUsb3GadgetPoll (Dwc);
    if (Dwc->TxBusy) {
      MicroSecondDelay (10);
    }
  }

  if (!Dwc->Configured || Dwc->TxBusy) {
    return EFI_NOT_READY;
  }

  CopyMem (Dwc->TxBuffer, Buffer, Size);
  Ctrl = TRB_CTRL_TRBCTL (TRBCTL_NORMAL);
  if ((Size != 0) && ((Size % BULK_MAX_PACKET) == 0)) {
    // Whole max packets: end the transfer with a zero-length packet.
    FillTrb (&Dwc->TxTrb[1], Dwc->TxBufferDevice, 0, Ctrl | TRB_CTRL_LST | TRB_CTRL_IOC);
    FillTrb (&Dwc->TxTrb[0], Dwc->TxBufferDevice, (UINT32)Size, Ctrl | TRB_CTRL_CHN);
  } else {
    FillTrb (&Dwc->TxTrb[0], Dwc->TxBufferDevice, (UINT32)Size, Ctrl | TRB_CTRL_LST | TRB_CTRL_IOC);
  }

  Dwc->TxBusy = TRUE;
  if (EFI_ERROR (StartTransfer (Dwc, EP1_IN, Dwc->TxTrbDevice, &Dwc->TxResource))) {
    Dwc->TxBusy = FALSE;
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

USB_DEVICE_PROTOCOL  mDwUsb3UsbDevice = {
  UsbDeviceStart,
  UsbDeviceSend,
  UsbDeviceStop
};
