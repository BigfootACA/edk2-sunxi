/** @file
  Inventra USB core, peripheral side: USB_DEVICE_PROTOCOL (Fastboot), PIO.
  EFI_USBFN_IO_PROTOCOL (InventraUsbFn.c) shares EP0 and role handling;
  one owns the controller at a time. All register access runs on a
  TPL_NOTIFY timer; client callbacks run at TPL_CALLBACK.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "InventraUsbDxe.h"

STATIC CONST MUSB_REGISTER_MAP  mMentorRegisters = {
  .FAddr      = 0x00,
  .Power      = 0x01,
  .IntrTx     = 0x02,
  .IntrRx     = 0x04,
  .IntrTxE    = 0x06,
  .IntrRxE    = 0x08,
  .IntrUsb    = 0x0A,
  .IntrUsbE   = 0x0B,
  .Frame      = 0x0C,
  .Index      = 0x0E,
  .TestMode   = 0x0F,
  .DevCtl     = 0x60,
  .TxMaxP     = 0x10,
  .TxCsr      = 0x12,
  .RxMaxP     = 0x14,
  .RxCsr      = 0x16,
  .RxCount    = 0x18,
  .TxFifoSz   = 0x62,
  .RxFifoSz   = 0x63,
  .TxFifoAdd  = 0x64,
  .RxFifoAdd  = 0x66,
  .Fifo0      = 0x20,
  .FifoStride = 4
};

STATIC MUSB   *mInventraUsbGadget;    // the USB_DEVICE_PROTOCOL controller
STATIC VOID   *mRegistration;

BOOLEAN
IsPeripheral (
  IN MUSB  *M
  )
{
  return (M->InventraUsb->IsPeripheral == NULL) || M->InventraUsb->IsPeripheral (M->InventraUsb);
}

/**
  Dual role: soft connect while the port is in the peripheral role only.
  TPL_CALLBACK at most.
**/
STATIC
VOID
FollowRole (
  IN MUSB  *M
  )
{
  BOOLEAN  Active;
  EFI_TPL  OldTpl;

  if (!M->Started) {
    return;
  }

  Active = IsPeripheral (M);
  if (Active == M->Running) {
    return;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (Active) {
    ControllerStart (M);
  } else {
    ControllerStop (M);
  }

  gBS->RestoreTPL (OldTpl);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: %a\n", (UINT64)M->Base, Active ? "peripheral role: connected" : "not peripheral: disconnected"));
}

VOID
ReadFifo (
  IN  MUSB   *M,
  IN  UINTN  Ep,
  OUT UINT8  *Buffer,
  IN  UINTN  Length
  )
{
  UINTN   Fifo;
  UINT32  Word;

  Fifo = M->Base + M->Regs.Fifo0 + Ep * M->Regs.FifoStride;
  if (((UINTN)Buffer & 3) == 0) {
    for ( ; Length >= 4; Length -= 4, Buffer += 4) {
      *(UINT32 *)Buffer = MmioRead32 (Fifo);
    }
  }

  for ( ; Length >= 4; Length -= 4, Buffer += 4) {
    Word = MmioRead32 (Fifo);
    CopyMem (Buffer, &Word, 4);
  }

  for ( ; Length > 0; Length--) {
    *Buffer++ = MmioRead8 (Fifo);
  }
}

VOID
WriteFifo (
  IN MUSB         *M,
  IN UINTN        Ep,
  IN CONST UINT8  *Buffer,
  IN UINTN        Length
  )
{
  UINTN   Fifo;
  UINT32  Word;

  Fifo = M->Base + M->Regs.Fifo0 + Ep * M->Regs.FifoStride;
  if (((UINTN)Buffer & 3) == 0) {
    for ( ; Length >= 4; Length -= 4, Buffer += 4) {
      MmioWrite32 (Fifo, *(CONST UINT32 *)Buffer);
    }
  }

  for ( ; Length >= 4; Length -= 4, Buffer += 4) {
    CopyMem (&Word, Buffer, 4);
    MmioWrite32 (Fifo, Word);
  }

  for ( ; Length > 0; Length--) {
    MmioWrite8 (Fifo, *Buffer++);
  }
}

//
// Bulk endpoints
//
STATIC
VOID
ConfigureBulk (
  IN MUSB  *M
  )
{
  W8 (M, Index, BULK_EP);
  W16 (M, TxMaxP, M->BulkMaxPacket);
  W16 (M, TxCsr, TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO);
  W16 (M, TxCsr, TXCSR_MODE | TXCSR_CLRDATATOG);
  W16 (M, RxMaxP, M->BulkMaxPacket);
  W16 (M, RxCsr, RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO);
  W16 (M, RxCsr, RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO);   // both buffers
  W8 (M, Index, 0);
  M->Configured = TRUE;
  M->TxBusy     = FALSE;
  M->TxDone     = FALSE;
  DEBUG ((DEBUG_INFO, "InventraUsb: configured (%a speed)\n", M->HighSpeed ? "high" : "full"));
}

STATIC
VOID
Unconfigure (
  IN MUSB  *M
  )
{
  if (M->Owner == InventraUsbOwnerUsbFn) {
    InventraUsbFnUnconfigure (M);             // also aborts transfers queued before SET_CONFIGURATION
  }

  M->Configured = FALSE;
  M->TxBusy     = FALSE;
  M->TxDone     = FALSE;
}

/**
  Next packet of the IN transfer (or its closing zero-length packet).
**/
STATIC
VOID
TxKick (
  IN MUSB  *M
  )
{
  UINTN   Chunk;
  UINT16  Csr;

  Chunk = MIN (M->TxLength - M->TxOffset, (UINTN)M->BulkMaxPacket);
  W8 (M, Index, BULK_EP);
  WriteFifo (M, BULK_EP, M->TxBuffer + M->TxOffset, Chunk);
  M->TxOffset += Chunk;
  if (Chunk == 0) {
    M->TxZlp = FALSE;                         // this is the zero-length packet
  }

  Csr = (R16 (M, TxCsr) | TXCSR_WZC_BITS | TXCSR_TXPKTRDY) & ~(UINT16)(TXCSR_UNDERRUN | TXCSR_FLUSHFIFO | TXCSR_CLRDATATOG);
  W16 (M, TxCsr, Csr);
  W8 (M, Index, 0);
}

STATIC
VOID
TxInterrupt (
  IN MUSB  *M
  )
{
  if (!M->TxBusy || M->TxDone) {
    return;
  }

  if ((M->TxOffset < M->TxLength) || M->TxZlp) {
    TxKick (M);
  } else {
    M->TxDone = TRUE;
  }
}

/**
  Move received OUT packets to the queue. PIO: keeps reading while the
  host sends back to back, a bounded number of packets per call.
**/
STATIC
VOID
RxDrain (
  IN MUSB  *M
  )
{
  UINT16  Csr;
  UINT16  Count;
  UINTN   Packets;
  UINTN   Waited;
  UINTN   Tail;
  VOID    *Data;

  W8 (M, Index, BULK_EP);
  for (Packets = 0, Waited = 0; Packets < RX_PACKETS_PER_DRAIN; ) {
    Csr = R16 (M, RxCsr);
    if ((Csr & RXCSR_RXPKTRDY) == 0) {
      if ((Packets == 0) || (Waited >= RX_SPIN_US)) {
        break;
      }

      MicroSecondDelay (1);
      Waited++;
      continue;
    }

    Count = R16 (M, RxCount);
    Data  = NULL;
    if (Count != 0) {
      Tail = (M->RxTail + 1) % RX_QUEUE_SIZE;
      Data = (Tail != M->RxHead) ? AllocatePool (Count) : NULL;
      if (Data == NULL) {
        break;                                // queue full: the FIFO holds it, NAKs meanwhile
      }

      ReadFifo (M, BULK_EP, Data, Count);
      M->RxQueue[M->RxTail].Data   = Data;
      M->RxQueue[M->RxTail].Length = Count;
      M->RxTail                    = Tail;
    }

    W16 (M, RxCsr, (Csr | RXCSR_WZC_BITS) & ~(UINT16)(RXCSR_RXPKTRDY | RXCSR_FLUSHFIFO | RXCSR_CLRDATATOG));
    Packets++;
    Waited = 0;
  }

  W8 (M, Index, 0);
}

//
// Endpoint 0
//

/**
  @return Bytes of the IN data stage put in Ep0Buffer, or -1 to stall.
**/
STATIC
INTN
StandardRequest (
  IN MUSB                *M,
  IN USB_DEVICE_REQUEST  *Request
  )
{
  UINT8                  Type;
  UINT8                  Index;
  UINT8                  *Buffer;
  USB_CONFIG_DESCRIPTOR  *Config;
  UINTN                  Ep;

  if (((Request->RequestType >> 5) & 3) != 0) {         // class / vendor
    return -1;
  }

  Buffer = M->Ep0Buffer;
  switch (Request->Request) {
    case USB_REQ_GET_DESCRIPTOR:
      Type  = (UINT8)(Request->Value >> 8);
      Index = (UINT8)Request->Value;
      if (Type == USB_DESC_TYPE_DEVICE) {
        CopyMem (Buffer, M->DeviceDescriptor, sizeof (USB_DEVICE_DESCRIPTOR));
        return sizeof (USB_DEVICE_DESCRIPTOR);
      }

      if ((Type == USB_DESC_TYPE_CONFIG) && (Index < M->DeviceDescriptor->NumConfigurations)) {
        Config = M->Descriptors[Index];
        if (Config->TotalLength > EP0_BUFFER_SIZE) {
          return -1;
        }

        CopyMem (Buffer, Config, Config->TotalLength);
        return Config->TotalLength;
      }

      if (Type == 0x06) {                    // DEVICE_QUALIFIER (USB 2.0 9.6.2)
        Buffer[0] = 10;
        Buffer[1] = 0x06;
        CopyMem (&Buffer[2], &M->DeviceDescriptor->BcdUSB, 2);
        Buffer[4] = M->DeviceDescriptor->DeviceClass;
        Buffer[5] = M->DeviceDescriptor->DeviceSubClass;
        Buffer[6] = M->DeviceDescriptor->DeviceProtocol;
        Buffer[7] = M->DeviceDescriptor->MaxPacketSize0;
        Buffer[8] = M->DeviceDescriptor->NumConfigurations;
        Buffer[9] = 0;
        return 10;
      }

      return -1;                             // strings, other speed: none

    case USB_REQ_SET_ADDRESS:
      //
      // MUSB: the address goes in once the status stage is over.
      //
      M->Address        = (UINT8)(Request->Value & 0x7F);
      M->AddressPending = TRUE;
      return 0;

    case USB_REQ_SET_CONFIG:
      if ((Request->Value & 0xFF) == 0) {
        Unconfigure (M);
      } else if (M->Owner == InventraUsbOwnerUsbFn) {
        Config = M->Descriptors[0];
        if ((Request->Value & 0xFF) != Config->ConfigurationValue) {
          return -1;
        }

        return EFI_ERROR (InventraUsbFnConfigure (M)) ? -1 : 0;
      } else {
        ConfigureBulk (M);
      }

      return 0;

    case USB_REQ_GET_CONFIG:
      Buffer[0] = M->Configured ? ((USB_CONFIG_DESCRIPTOR *)M->Descriptors[0])->ConfigurationValue : 0;
      return 1;

    case USB_REQ_GET_STATUS:
      Buffer[0] = ((Request->RequestType & 0x1F) == USB_TARGET_DEVICE) ? 1 : 0;   // self powered
      Buffer[1] = 0;
      if (((Request->RequestType & 0x1F) == USB_TARGET_ENDPOINT) && (M->Owner == InventraUsbOwnerUsbFn)) {
        Ep        = ((Request->Index & 0x0F) << 1) | (((Request->Index & USB_ENDPOINT_DIR_IN) != 0) ? 1 : 0);
        Buffer[0] = InventraUsbFnHalted (M, Ep) ? 1 : 0;
      }

      return 2;

    case USB_REQ_CLEAR_FEATURE:
    case USB_REQ_SET_FEATURE:
      if (((Request->RequestType & 0x1F) == USB_TARGET_ENDPOINT) && (Request->Value == USB_FEATURE_ENDPOINT_HALT)) {
        Ep = Request->Index & 0x0F;
        if ((M->Owner == InventraUsbOwnerUsbFn) && (Ep != 0)) {
          InventraUsbFnHostHalt (M, (Ep << 1) | (((Request->Index & USB_ENDPOINT_DIR_IN) != 0) ? 1 : 0), Request->Request == USB_REQ_SET_FEATURE);
        } else if (Ep == BULK_EP) {
          W8 (M, Index, BULK_EP);
          if ((Request->Index & 0x80) != 0) {
            W16 (
              M,
              TxCsr,
              (Request->Request == USB_REQ_SET_FEATURE) ? (TXCSR_MODE | TXCSR_SENDSTALL) : (TXCSR_MODE | TXCSR_CLRDATATOG)
              );
          } else {
            W16 (M, RxCsr, (Request->Request == USB_REQ_SET_FEATURE) ? RXCSR_SENDSTALL : RXCSR_CLRDATATOG);
          }

          W8 (M, Index, 0);
        }
      }

      return 0;                              // remote wakeup, test mode: accepted, unused

    case USB_REQ_SET_INTERFACE:
      return 0;                              // UsbFnIo: InventraUsbFnForwardSetup

    case USB_REQ_GET_INTERFACE:
      if (M->Owner == InventraUsbOwnerUsbFn) {
        return InventraUsbFnGetInterface (M, Request->Index, Buffer);
      }

      Buffer[0] = 0;
      return 1;

    default:
      return -1;
  }
}

/**
  Next packet of the endpoint 0 IN data stage.
**/
VOID
Ep0SendChunk (
  IN MUSB  *M
  )
{
  UINTN    Chunk;
  BOOLEAN  Last;

  Chunk = MIN (M->Ep0Length - M->Ep0Offset, (UINTN)EP0_MAX_PACKET);
  WriteFifo (M, 0, M->Ep0Buffer + M->Ep0Offset, Chunk);
  M->Ep0Offset += Chunk;
  Last          = (M->Ep0Offset == M->Ep0Length) && ((Chunk < EP0_MAX_PACKET) || !M->Ep0Zlp);
  W16 (M, TxCsr, CSR0_TXPKTRDY | (Last ? CSR0_DATAEND : 0));
  if (Last) {
    M->Ep0State = Ep0Status;
  }
}

STATIC
VOID
Ep0Setup (
  IN MUSB  *M
  )
{
  USB_DEVICE_REQUEST  Request;
  INTN                Length;

  if (R16 (M, RxCount) != sizeof (Request)) {
    W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_SENDSTALL);
    return;
  }

  ReadFifo (M, 0, (UINT8 *)&Request, sizeof (Request));
  if ((M->Owner == InventraUsbOwnerUsbFn) && InventraUsbFnForwardSetup (M, &Request)) {
    return;
  }

  Length = StandardRequest (M, &Request);
  DEBUG ((DEBUG_VERBOSE, "InventraUsb: SETUP %02x %02x %04x %04x %04x -> %d\n", Request.RequestType, Request.Request,
    Request.Value, Request.Index, Request.Length, (INT32)Length));
  if ((Length < 0) || ((Request.Length != 0) && ((Request.RequestType & USB_ENDPOINT_DIR_IN) == 0))) {
    W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_SENDSTALL);     // unsupported, or OUT data stage
    M->AddressPending = FALSE;
    return;
  }

  if (Request.Length == 0) {
    W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_DATAEND);
    M->Ep0State = Ep0Status;
    return;
  }

  M->Ep0Length = MIN ((UINTN)Length, (UINTN)Request.Length);
  M->Ep0Offset = 0;
  M->Ep0Zlp    = (M->Ep0Length < Request.Length);       // short answer: end it explicitly
  M->Ep0State  = Ep0Tx;
  W16 (M, TxCsr, CSR0_SVDRXPKTRDY);
  Ep0SendChunk (M);
}

STATIC
VOID
Ep0Interrupt (
  IN MUSB  *M
  )
{
  UINT16  Csr;

  W8 (M, Index, 0);
  Csr = R16 (M, TxCsr);
  if ((Csr & CSR0_SENTSTALL) != 0) {
    W16 (M, TxCsr, Csr & ~(UINT16)CSR0_SENTSTALL);
    M->Ep0State = Ep0Idle;
    Csr         = R16 (M, TxCsr);
  }

  if ((Csr & CSR0_SETUPEND) != 0) {         // host ended the transfer early
    W16 (M, TxCsr, CSR0_SVDSETUPEND);
    M->Ep0State       = Ep0Idle;
    M->AddressPending = FALSE;
    M->Ep0ClientData  = FALSE;
    Csr               = R16 (M, TxCsr);
  }

  switch (M->Ep0State) {
    case Ep0Tx:
      if ((Csr & CSR0_TXPKTRDY) == 0) {
        Ep0SendChunk (M);
      }

      return;

    case Ep0Rx:
      if ((Csr & CSR0_RXPKTRDY) != 0) {
        InventraUsbFnEp0Interrupt (M, Csr);
      }

      return;

    case Ep0WaitClient:
      return;                                 // SETUP kept unserviced until the client answers

    case Ep0Status:
      //
      // Status stage over.
      //
      if (M->AddressPending) {
        W8 (M, FAddr, M->Address);
        M->AddressPending = FALSE;
      }

      if (M->Ep0ClientData) {
        InventraUsbFnEp0Interrupt (M, Csr);   // IN data stage of the client: completion
      }

      M->Ep0State = Ep0Idle;
      break;

    default:
      break;
  }

  if ((Csr & CSR0_RXPKTRDY) != 0) {
    Ep0Setup (M);
  }
}

//
// Controller
//
STATIC
VOID
BusReset (
  IN MUSB  *M
  )
{
  BOOLEAN  HighSpeed;

  if (M->Owner == InventraUsbOwnerUsbFn) {
    InventraUsbFnDumpQueued (M);
  }

  Unconfigure (M);
  W8 (M, FAddr, 0);
  M->Ep0State       = Ep0Idle;
  M->AddressPending = FALSE;
  HighSpeed         = (R8 (M, Power) & POWER_HSMODE) != 0;
  M->BulkMaxPacket  = HighSpeed ? BULK_FIFO_SIZE : 64;
  //
  // A port left in SE0 (host gave up, port disabled) reads as one reset
  // after the other: report a change only.
  //
  DEBUG ((((HighSpeed != M->HighSpeed) || !M->SeenReset) ? DEBUG_INFO : DEBUG_VERBOSE, "InventraUsb: bus reset, %a speed\n", HighSpeed ? "high" : "full"));
  M->HighSpeed = HighSpeed;
  M->SeenReset = TRUE;
  if (M->Owner == InventraUsbOwnerUsbFn) {
    InventraUsbFnBusEvent (M, INTRUSB_RESET);
  }
}

/**
  Process the controller's events. TPL_NOTIFY, never nested.
**/
STATIC
VOID
DrainLocked (
  IN MUSB  *M
  )
{
  UINT8   Usb;
  UINT16  Tx;
  UINT16  Rx;

  if (!M->Running) {
    return;
  }

  Usb = R8 (M, IntrUsb);
  Tx  = R16 (M, IntrTx);
  Rx  = R16 (M, IntrRx);                    // OUT: RXCSR is polled below
  if ((M->InventraUsb->Quirks & MUSB_QUIRK_W1C_INTERRUPTS) != 0) {
    W8 (M, IntrUsb, Usb);
    W16 (M, IntrTx, Tx);
    W16 (M, IntrRx, Rx);
  }

  if ((Usb & INTRUSB_RESET) != 0) {
    BusReset (M);
  }

  if ((Usb & INTRUSB_DISCONNECT) != 0) {
    Unconfigure (M);
  }

  if (M->Owner == InventraUsbOwnerUsbFn) {
    if ((Usb & (INTRUSB_DISCONNECT | INTRUSB_SUSPEND | INTRUSB_RESUME)) != 0) {
      InventraUsbFnBusEvent (M, Usb & (INTRUSB_DISCONNECT | INTRUSB_SUSPEND | INTRUSB_RESUME));
    }

    if ((Tx & BIT0) != 0) {
      Ep0Interrupt (M);
    }

    if (M->Configured) {
      InventraUsbFnService (M);               // endpoint status polled, not the interrupt bits
    }

    return;
  }

  if ((Tx & BIT0) != 0) {
    Ep0Interrupt (M);
  }

  if ((Tx & (1U << BULK_EP)) != 0) {
    TxInterrupt (M);
  }

  if (M->Configured) {
    RxDrain (M);
  }
}

VOID
Drain (
  IN MUSB  *M
  )
{
  EFI_TPL  OldTpl;

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (!M->InDrain) {
    M->InDrain = TRUE;
    DrainLocked (M);
    M->InDrain = FALSE;
  }

  gBS->RestoreTPL (OldTpl);
}

/**
  Drain, then hand OUT data and IN completions to the client. TPL_CALLBACK
  at most.
**/
STATIC
VOID
Deliver (
  IN MUSB  *M
  )
{
  EFI_TPL  OldTpl;
  VOID     *Data;
  UINT32   Length;

  if (M->InDeliver) {
    return;
  }

  FollowRole (M);
  Drain (M);
  if (M->Owner != InventraUsbOwnerUsbDevice) {
    return;                                   // UsbFnIo: the client takes its events
  }

  M->InDeliver = TRUE;
  for ( ; ;) {
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    if (M->RxHead == M->RxTail) {
      gBS->RestoreTPL (OldTpl);
      break;
    }

    Data      = M->RxQueue[M->RxHead].Data;
    Length    = M->RxQueue[M->RxHead].Length;
    M->RxHead = (M->RxHead + 1) % RX_QUEUE_SIZE;
    gBS->RestoreTPL (OldTpl);
    if (M->RxCallback != NULL) {
      M->RxCallback (Length, Data);         // the client frees it
    } else {
      FreePool (Data);
    }
  }

  if (M->TxDone) {
    M->TxDone = FALSE;
    M->TxBusy = FALSE;
    if (M->TxCallback != NULL) {
      M->TxCallback (BULK_EP);
    }
  }

  M->InDeliver = FALSE;
}

STATIC
VOID
EFIAPI
DrainTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  Drain (Context);
}

STATIC
VOID
EFIAPI
DeliverTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  Deliver (Context);
}

/**
  Soft disconnect, interrupts off, queued data dropped. TPL_NOTIFY.
**/
VOID
ControllerStop (
  IN MUSB  *M
  )
{
  if ((R8 (M, Power) & POWER_SOFTCONN) != 0) {
    W8 (M, Power, 0);
    MicroSecondDelay (DISCONNECT_US);         // long enough for the host to see it
  }

  W16 (M, IntrTxE, 0);
  W16 (M, IntrRxE, 0);
  W8 (M, IntrUsbE, 0);
  if ((M->InventraUsb->Quirks & MUSB_QUIRK_SUNXI_INNER_DMA) != 0) {
    UINTN  Ch;

    for (Ch = 0; Ch < SUNXI_DMA_CHANNELS; Ch++) {
      MmioAnd32 (M->Base + SUNXI_DMA_CFG (Ch), ~(UINT32)SUNXI_DMA_CFG_START);
    }

    MmioWrite32 (M->Base + SUNXI_DMA_INTE, 0);
    MmioWrite32 (M->Base + SUNXI_DMA_INTS, 0xFFFF);
  }

  M->Running = FALSE;
  if (M->Owner == InventraUsbOwnerUsbFn) {
    InventraUsbFnDetach (M);
    M->Configured = FALSE;
    return;
  }

  Unconfigure (M);
  while (M->RxHead != M->RxTail) {
    FreePool (M->RxQueue[M->RxHead].Data);
    M->RxHead = (M->RxHead + 1) % RX_QUEUE_SIZE;
  }
}

/**
  FIFOs, interrupt enables (polled: they only gate the status bits), then
  soft connect at high speed. TPL_NOTIFY.
**/
VOID
ControllerStart (
  IN MUSB  *M
  )
{
  ControllerStop (M);
  if ((M->InventraUsb->Quirks & MUSB_QUIRK_W1C_INTERRUPTS) != 0) {
    W8 (M, IntrUsb, 0xFF);
    W16 (M, IntrTx, 0xFFFF);
    W16 (M, IntrRx, 0xFFFF);
  } else {
    R8 (M, IntrUsb);
    R16 (M, IntrTx);
    R16 (M, IntrRx);
  }
  W8 (M, FAddr, 0);

  if (M->Owner == InventraUsbOwnerUsbFn) {
    InventraUsbFnSetupFifos (M);
    W16 (M, IntrTxE, 0xFFFF);
    W16 (M, IntrRxE, 0xFFFE);
  } else {
    W8 (M, Index, BULK_EP);
    W8 (M, TxFifoSz, FIFOSZ (BULK_FIFO_SIZE));
    W16 (M, TxFifoAdd, FIFO_TX_ADDR / 8);
    W8 (M, RxFifoSz, FIFOSZ (BULK_FIFO_SIZE) | FIFOSZ_DPB);
    W16 (M, RxFifoAdd, FIFO_RX_ADDR / 8);
    W8 (M, Index, 0);
    W16 (M, IntrTxE, BIT0 | (1U << BULK_EP));
    W16 (M, IntrRxE, 1U << BULK_EP);
  }

  W8 (M, IntrUsbE, INTRUSB_RESET | INTRUSB_DISCONNECT | INTRUSB_SUSPEND | INTRUSB_RESUME);

  M->Ep0State       = Ep0Idle;
  M->AddressPending = FALSE;
  M->HighSpeed      = FALSE;
  M->BulkMaxPacket  = 64;
  M->Running        = TRUE;
  M->SeenReset      = FALSE;
  W8 (M, Power, POWER_HSENAB | POWER_SOFTCONN);
}

//
// USB_DEVICE_PROTOCOL (one instance)
//

/**
  Free UsbDeviceStart()'s descriptor copies. Controller stopped.
**/
STATIC
VOID
FreeDescriptors (
  IN MUSB  *M
  )
{
  UINTN  Index;

  if ((M->DeviceDescriptor != NULL) && (M->Descriptors != NULL)) {
    for (Index = 0; Index < M->DeviceDescriptor->NumConfigurations; Index++) {
      FreePool (M->Descriptors[Index]);
    }
  }

  if (M->Descriptors != NULL) {
    FreePool (M->Descriptors);
  }

  if (M->DeviceDescriptor != NULL) {
    FreePool (M->DeviceDescriptor);
  }

  M->Descriptors      = NULL;
  M->DeviceDescriptor = NULL;
}

STATIC
EFI_STATUS
EFIAPI
UsbDeviceStop (
  VOID
  )
{
  MUSB     *M;
  EFI_TPL  OldTpl;

  M = mInventraUsbGadget;
  if ((M == NULL) || (M->Owner != InventraUsbOwnerUsbDevice)) {
    return EFI_NOT_STARTED;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  ControllerStop (M);                            // soft disconnect, queued data dropped
  M->Started    = FALSE;
  M->Owner      = InventraUsbOwnerNone;
  M->RxCallback = NULL;
  M->TxCallback = NULL;
  FreeDescriptors (M);
  gBS->RestoreTPL (OldTpl);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: device stopped\n", (UINT64)M->Base));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UsbDeviceStart (
  IN USB_DEVICE_DESCRIPTOR   *DeviceDescriptor,
  IN VOID                    **Descriptors,
  IN USB_DEVICE_RX_CALLBACK  RxCallback,
  IN USB_DEVICE_TX_CALLBACK  TxCallback
  )
{
  MUSB     *M;
  EFI_TPL  OldTpl;
  VOID     **Copies;
  UINTN    Index;

  M = mInventraUsbGadget;
  if ((M == NULL) || (DeviceDescriptor == NULL) || (Descriptors == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (M->Owner == InventraUsbOwnerUsbFn) {
    DEBUG ((DEBUG_ERROR, "InventraUsb: 0x%lx: in use by an EFI_USBFN_IO_PROTOCOL client\n", (UINT64)M->Base));
    return EFI_ACCESS_DENIED;
  }

  UsbDeviceStop ();                              // a restart without Stop()

  //
  // Keep copies: callers may pass the array (or the descriptors) on their
  // stack (EmbeddedPkg FastbootTransportUsb does).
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

  OldTpl              = gBS->RaiseTPL (TPL_NOTIFY);
  M->DeviceDescriptor = AllocateCopyPool (sizeof (USB_DEVICE_DESCRIPTOR), DeviceDescriptor);
  M->Descriptors      = Copies;
  M->RxCallback       = RxCallback;
  M->TxCallback       = TxCallback;
  M->Owner            = InventraUsbOwnerUsbDevice;
  M->Started          = TRUE;
  if (IsPeripheral (M)) {
    ControllerStart (M);
  } else {
    ControllerStop (M);
  }
  gBS->RestoreTPL (OldTpl);

  StartTimers (M);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: device started\n", (UINT64)M->Base));
  return EFI_SUCCESS;
}

VOID
StartTimers (
  IN MUSB  *M
  )
{
  if (M->DrainEvent == NULL) {
    gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_NOTIFY, DrainTimer, M, &M->DrainEvent);
    gBS->SetTimer (M->DrainEvent, TimerPeriodic, DRAIN_PERIOD);
    gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, DeliverTimer, M, &M->DeliverEvent);
    gBS->SetTimer (M->DeliverEvent, TimerPeriodic, DELIVER_PERIOD);
  }
}

STATIC
EFI_STATUS
EFIAPI
UsbDeviceSend (
  IN       UINT8  EndpointIndex,
  IN       UINTN  Size,
  IN CONST VOID   *Buffer
  )
{
  MUSB     *M;
  UINTN    Us;
  EFI_TPL  OldTpl;

  M = mInventraUsbGadget;
  if ((M == NULL) || (EndpointIndex != BULK_EP) || (Size > TX_BUFFER_SIZE) || ((Size != 0) && (Buffer == NULL))) {
    return EFI_INVALID_PARAMETER;
  }

  if (M->Owner != InventraUsbOwnerUsbDevice) {
    return EFI_NOT_READY;
  }

  //
  // One IN transfer at a time: let the previous one finish (the caller is
  // not supposed to send again before TxCallback, Fastboot does anyway).
  //
  for (Us = 0; M->TxBusy && !M->InDeliver && (Us < 2000 * 1000); Us += 10) {
    Deliver (M);
    if (M->TxBusy) {
      MicroSecondDelay (10);
    }
  }

  if (!M->Configured || M->TxBusy) {
    return EFI_NOT_READY;
  }

  CopyMem (M->TxBuffer, Buffer, Size);
  OldTpl      = gBS->RaiseTPL (TPL_NOTIFY);
  M->TxLength = Size;
  M->TxOffset = 0;
  M->TxZlp    = (Size == 0) || ((Size % M->BulkMaxPacket) == 0);
  M->TxBusy   = TRUE;
  M->TxDone   = FALSE;
  TxKick (M);
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC USB_DEVICE_PROTOCOL  mInventraUsbUsbDevice = {
  UsbDeviceStart,
  UsbDeviceSend,
  UsbDeviceStop
};

//
// Driver
//
STATIC
VOID
AddController (
  IN MUSB_DEVICE_PROTOCOL  *InventraUsb
  )
{
  MUSB        *M;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  if (InventraUsb->Revision < MUSB_DEVICE_PROTOCOL_REVISION) {
    return;
  }

  M = AllocateZeroPool (sizeof (*M));
  if (M == NULL) {
    return;
  }

  M->Signature   = MUSB_SIGNATURE;
  M->InventraUsb = InventraUsb;
  M->Base        = (UINTN)InventraUsb->BaseAddress;
  CopyMem (&M->Regs, (InventraUsb->Registers != NULL) ? InventraUsb->Registers : &mMentorRegisters, sizeof (M->Regs));

  //
  // USB_DEVICE_PROTOCOL (one instance) on the platform's USB device port;
  // EFI_USBFN_IO_PROTOCOL on every controller (it checks the FIFO RAM
  // against the client's endpoints).
  //
  Handle = NULL;
  if ((InventraUsb->FifoRamSize != 0) && (InventraUsb->FifoRamSize < FIFO_BYTES_NEEDED)) {
    DEBUG ((DEBUG_ERROR, "InventraUsb: 0x%lx: FIFO RAM %u bytes, %u needed\n", (UINT64)M->Base, InventraUsb->FifoRamSize, FIFO_BYTES_NEEDED));
  } else if (((InventraUsb->Quirks & MUSB_QUIRK_NO_USB_DEVICE) != 0) || (mInventraUsbGadget != NULL)) {
    DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: not the USB device port\n", (UINT64)M->Base));
  } else {
    M->RxQueue  = AllocateZeroPool (RX_QUEUE_SIZE * sizeof (MUSB_RX_PACKET));
    M->TxBuffer = AllocatePool (TX_BUFFER_SIZE);
    if ((M->RxQueue == NULL) || (M->TxBuffer == NULL)) {
      return;
    }

    mInventraUsbGadget = M;
    Status      = gBS->InstallMultipleProtocolInterfaces (&Handle, &gUsbDeviceProtocolGuid, &mInventraUsbUsbDevice, NULL);
    DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: USB device port (FIFO RAM %u): %r\n", (UINT64)M->Base, InventraUsb->FifoRamSize, Status));
  }

  Status = InventraUsbFnInstall (M, &Handle);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: EFI_USBFN_IO_PROTOCOL (FIFO RAM %u, %u endpoints): %r\n", (UINT64)M->Base,
    InventraUsb->FifoRamSize, InventraUsb->Endpoints, Status));
}

STATIC
VOID
EFIAPI
OnInventraUsbDevice (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE            Handle;
  UINTN                 Size;
  MUSB_DEVICE_PROTOCOL  *InventraUsb;

  for ( ; ;) {
    Size = sizeof (Handle);
    if (EFI_ERROR (gBS->LocateHandle (ByRegisterNotify, NULL, mRegistration, &Size, &Handle))) {
      return;
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gInventraUsbDeviceProtocolGuid, (VOID **)&InventraUsb))) {
      AddController (InventraUsb);
    }
  }
}

EFI_STATUS
EFIAPI
InventraUsbDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Event;

  Event = EfiCreateProtocolNotifyEvent (&gInventraUsbDeviceProtocolGuid, TPL_CALLBACK, OnInventraUsbDevice, NULL, &mRegistration);
  return (Event != NULL) ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
}
