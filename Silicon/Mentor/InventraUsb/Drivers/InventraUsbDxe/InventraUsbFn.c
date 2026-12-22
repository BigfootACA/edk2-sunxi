/** @file
  Inventra USB peripheral side: EFI_USBFN_IO_PROTOCOL 1.1, PIO on the
  endpoint FIFOs, high speed, 512-byte bulk endpoints.

  Ownership, control-request and alternate-setting handling follow
  DwUsb3UsbFn.c. Bulk data moves on the 1 ms event timer and on every
  EventHandler / Transfer call.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "InventraUsbDxe.h"

#define EP_NUMBER(Ep)   ((UINT8)((Ep) >> 1))
#define EP_IS_IN(Ep)    (((Ep) & 1) != 0)
#define FN_FIFO_SIZE    512

#pragma pack (1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  UINT64                      BaseAddress;
  EFI_DEVICE_PATH_PROTOCOL    End;
} MUSB_FN_PATH;
#pragma pack ()

STATIC CONST MUSB_FN_PATH  mFnPathTemplate = {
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
  IN MUSB               *M,
  IN EFI_USBFN_MESSAGE  Message,
  IN CONST VOID         *Payload OPTIONAL,
  IN UINTN              PayloadSize
  )
{
  UINTN        Tail;
  MUSB_FN_MSG  *Msg;

  Tail = (M->FnMsgTail + 1) % FN_MSG_QUEUE_SIZE;
  if (Tail == M->FnMsgHead) {
    DEBUG ((DEBUG_ERROR, "InventraUsb: UsbFn message queue full, message %u dropped\n", Message));
    return FALSE;
  }

  Msg = &M->FnMsg[M->FnMsgTail];
  ZeroMem (&Msg->Payload, sizeof (Msg->Payload));
  Msg->Message = Message;
  if (Payload != NULL) {
    CopyMem (&Msg->Payload, Payload, PayloadSize);
  }

  M->FnMsgTail = Tail;
  return TRUE;
}

//
// Bulk endpoints (TPL_NOTIFY; Index is put back to 0)
//

/**
  Finish the queued transfer of Ep and, if Notify, report it.
**/
STATIC
VOID
CompleteEp (
  IN MUSB                       *M,
  IN UINTN                      Ep,
  IN EFI_USBFN_TRANSFER_STATUS  Status,
  IN BOOLEAN                    Notify
  )
{
  MUSB_FN_EP                 *FnEp;
  EFI_USBFN_TRANSFER_RESULT  Result;

  FnEp = &M->FnEp[Ep];
  if (!FnEp->Queued) {
    return;
  }

  FnEp->Queued     = FALSE;
  FnEp->ZlpPending = FALSE;
  if (Notify) {
    Result.BytesTransferred = MIN (FnEp->Offset, FnEp->Length);
    Result.TransferStatus   = Status;
    Result.EndpointIndex    = EP_NUMBER (Ep);
    Result.Direction        = EP_IS_IN (Ep) ? EfiUsbEndpointDirectionDeviceTx : EfiUsbEndpointDirectionDeviceRx;
    Result.Buffer           = FnEp->Buffer;
    QueueMessage (M, EP_IS_IN (Ep) ? EfiUsbMsgEndpointStatusChangedTx : EfiUsbMsgEndpointStatusChangedRx, &Result, sizeof (Result));
  }
}

/**
  Drop what the FIFO of Ep holds. Index selected.
**/
STATIC
VOID
FlushFifo (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  UINT16  Csr;

  if (EP_IS_IN (Ep)) {
    Csr = R16 (M, TxCsr);
    if ((Csr & TXCSR_FIFONOTEMPTY) != 0) {
      W16 (M, TxCsr, TXCSR_MODE | TXCSR_FLUSHFIFO);
      W16 (M, TxCsr, TXCSR_MODE | TXCSR_FLUSHFIFO);   // both buffers
    }
  } else {
    Csr = R16 (M, RxCsr);
    if ((Csr & RXCSR_RXPKTRDY) != 0) {
      W16 (M, RxCsr, RXCSR_FLUSHFIFO);
      W16 (M, RxCsr, RXCSR_FLUSHFIFO);
    }
  }
}

/**
  The transfer of Ep starts over from its first byte.
**/
STATIC
VOID
RewindEp (
  IN MUSB_FN_EP  *FnEp
  )
{
  FnEp->Offset     = 0;
  FnEp->ZlpPending = (FnEp->Length == 0) || (FnEp->ZeroLength && ((FnEp->Length % FnEp->MaxPacket) == 0));
}

//
// Allwinner inner DMA (MUSB_QUIRK_SUNXI_INNER_DMA). Channel 2 * (n - 1)
// serves bulk OUT endpoint n, the next one bulk IN endpoint n. The CSR
// DMA bits are in the high byte, written alone (byte access) as the vendor
// BSP does, so that the write-0-to-clear bits of the low byte stay.
//

//
// DEBUG builds: DMA throughput accounting.
//
STATIC UINT64  mDmaStartTick[SUNXI_DMA_CHANNELS];
STATIC UINT64  mDmaLastEnd;
STATIC UINT64  mDmaTicks;
STATIC UINT64  mGapTicks;
STATIC UINT64  mDmaBytes;
STATIC UINT64  mDmaCount;

/**
  @return TRUE while an inner DMA channel runs.
**/
STATIC
BOOLEAN
DmaBusy (
  IN MUSB  *M
  )
{
  UINTN  Ep;

  for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
    if (M->FnEp[Ep].DmaActive) {
      return TRUE;
    }
  }

  return FALSE;
}

/**
  @return TRUE while an IN endpoint other than Ep still has a packet in its
          FIFO. Index left selecting Ep.
**/
STATIC
BOOLEAN
OtherTxPending (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  UINTN    Other;
  BOOLEAN  Pending;

  Pending = FALSE;
  for (Other = 3; (Other < FN_EP_COUNT) && !Pending; Other += 2) {
    if ((Other == Ep) || !M->FnEp[Other].Enabled) {
      continue;
    }

    W8 (M, Index, EP_NUMBER (Other));
    Pending = (R16 (M, TxCsr) & (TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY)) != 0;
  }

  W8 (M, Index, EP_NUMBER (Ep));
  return Pending;
}


STATIC
UINTN
DmaChannel (
  IN UINTN  Ep
  )
{
  return Ep - 2;                                // (n << 1 | IN) - 2
}

/**
  @return TRUE when [Buffer + Offset, + Length) can go by DMA: whole max
          packets, a word aligned start (OUT: whole cache lines, the range
          is invalidated) below the 35-bit DMA limit.
**/
STATIC
BOOLEAN
DmaUsable (
  IN MUSB        *M,
  IN UINTN       Ep,
  IN MUSB_FN_EP  *FnEp,
  IN UINTN       Length
  )
{
  UINTN  Address;

  if (!M->FnInnerDma || (DmaChannel (Ep) >= SUNXI_DMA_CHANNELS) || (Length < FnEp->MaxPacket)) {
    return FALSE;
  }

  Address = (UINTN)(FnEp->Buffer + FnEp->Offset);
  if ((Address & (EP_IS_IN (Ep) ? 3 : (SUNXI_DMA_ALIGN - 1))) != 0) {
    return FALSE;
  }

  return ((UINT64)Address + Length - 1) <= SUNXI_DMA_MAX_ADDRESS;
}

/**
  Endpoint DMA request mode 1 on / off. Index selected.
**/
STATIC
VOID
DmaEndpointMode (
  IN MUSB     *M,
  IN UINTN    Ep,
  IN BOOLEAN  On
  )
{
  UINTN  Csr;
  UINT8  High;

  if (EP_IS_IN (Ep)) {
    Csr  = M->Base + M->Regs.TxCsr + 1;
    High = MmioRead8 (Csr);
    if (On) {
      MmioWrite8 (Csr, High | (UINT8)((TXCSR_AUTOSET | TXCSR_MODE | TXCSR_DMAREQENAB | TXCSR_DMAREQMODE) >> 8));
    } else {
      // DMAREQENAB and DMAREQMODE cannot be cleared in the same write.
      MmioWrite8 (Csr, High & (UINT8)~((TXCSR_AUTOSET | TXCSR_DMAREQENAB) >> 8));
      MmioWrite8 (Csr, MmioRead8 (Csr) & (UINT8)~(TXCSR_DMAREQMODE >> 8));
    }
  } else {
    Csr = M->Base + M->Regs.RxCsr + 1;
    if (On) {
      MmioWrite8 (Csr, MmioRead8 (Csr) | (UINT8)(RXCSR_DMAREQMODE >> 8));
      MmioWrite8 (Csr, MmioRead8 (Csr) | (UINT8)((RXCSR_AUTOCLEAR | RXCSR_DMAREQENAB) >> 8));
      MmioWrite8 (Csr, MmioRead8 (Csr) & (UINT8)~(RXCSR_DMAREQMODE >> 8));
      MmioWrite8 (Csr, MmioRead8 (Csr) | (UINT8)(RXCSR_DMAREQMODE >> 8));
    } else {
      MmioWrite8 (Csr, MmioRead8 (Csr) & (UINT8)~((RXCSR_AUTOCLEAR | RXCSR_DMAREQMODE | RXCSR_DMAREQENAB) >> 8));
    }
  }
}

/**
  Start the channel of Ep on [Offset, Offset + Length). Index selected.
**/
STATIC
VOID
DmaStart (
  IN MUSB   *M,
  IN UINTN  Ep,
  IN UINTN  Length
  )
{
  MUSB_FN_EP  *FnEp;
  UINTN       Ch;
  UINT64      Address;
  UINTN       ExtReg;
  UINTN       Shift;

  FnEp    = &M->FnEp[Ep];
  Ch      = DmaChannel (Ep);
  Address = (UINT64)(UINTN)(FnEp->Buffer + FnEp->Offset);

  if (EP_IS_IN (Ep)) {
    WriteBackDataCacheRange (FnEp->Buffer + FnEp->Offset, Length);
  } else {
    WriteBackInvalidateDataCacheRange (FnEp->Buffer + FnEp->Offset, Length);
  }

  DmaEndpointMode (M, Ep, TRUE);

  MmioWrite32 (M->Base + SUNXI_DMA_CFG (Ch), 0);
  MmioWrite32 (M->Base + SUNXI_DMA_INTS, 1U << Ch);
  MmioWrite32 (
    M->Base + SUNXI_DMA_CFG (Ch),
    SUNXI_DMA_CFG_BURST (FnEp->MaxPacket) | (EP_IS_IN (Ep) ? 0 : SUNXI_DMA_CFG_RX) | SUNXI_DMA_CFG_EP (EP_NUMBER (Ep))
    );
  MmioWrite32 (M->Base + SUNXI_DMA_ADDR (Ch), (UINT32)Address);
  ExtReg = (Ch < 10) ? SUNXI_DMA_ADDR_EXT0 : SUNXI_DMA_ADDR_EXT1;
  Shift  = 3 * ((Ch < 10) ? Ch : (Ch - 10));
  MmioAndThenOr32 (M->Base + ExtReg, ~(UINT32)(7U << Shift), (UINT32)(RShiftU64 (Address, 32) & 7) << Shift);
  MmioWrite32 (M->Base + SUNXI_DMA_BC (Ch), (UINT32)Length);
  MmioOr32 (M->Base + SUNXI_DMA_INTE, 1U << Ch);
  MmioOr32 (M->Base + SUNXI_DMA_CFG (Ch), SUNXI_DMA_CFG_START);

  FnEp->DmaActive = TRUE;
  FnEp->DmaLength = Length;
  FnEp->DmaPolls  = 0;

  DEBUG_CODE_BEGIN ();
  mDmaStartTick[Ch] = GetPerformanceCounter ();
  if (mDmaLastEnd != 0) {
    mGapTicks += mDmaStartTick[Ch] - mDmaLastEnd;
  }

  DEBUG_CODE_END ();

  DEBUG_CODE_BEGIN ();
  STATIC UINTN  mDmaTraces;

  if (mDmaTraces < 4) {
    mDmaTraces++;
    DEBUG ((
      DEBUG_INFO,
      "InventraUsb: DMA ch %u ep 0x%02x %lu bytes @ 0x%lx: CFG 0x%08x BC 0x%x RBC 0x%x INTS 0x%x TXCSR 0x%04x RXCSR 0x%04x VEND0 0x%02x\n",
      (UINT32)Ch,
      (UINT32)(EP_NUMBER (Ep) | (EP_IS_IN (Ep) ? 0x80 : 0)),
      (UINT64)Length,
      Address,
      MmioRead32 (M->Base + SUNXI_DMA_CFG (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_BC (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_RESIDUAL (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_INTS),
      R16 (M, TxCsr),
      R16 (M, RxCsr),
      MmioRead8 (M->Base + 0x43)
      ));
  }

  DEBUG_CODE_END ();
}

/**
  @return TRUE once the channel of Ep has moved everything.
**/
STATIC
BOOLEAN
DmaDone (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  UINTN  Ch;

  //
  // Done: the channel cleared START and raised its INTS bit. Not the
  // residual count reaching zero: the last burst is still on its way to
  // the FIFO then, stopping the channel loses it and wedges the channel.
  //
  Ch = DmaChannel (Ep);
  if (((MmioRead32 (M->Base + SUNXI_DMA_INTS) & (1U << Ch)) != 0) ||
      ((MmioRead32 (M->Base + SUNXI_DMA_CFG (Ch)) & SUNXI_DMA_CFG_START) == 0))
  {
    return TRUE;
  }

  if (++M->FnEp[Ep].DmaPolls == 20000) {
    DEBUG ((
      DEBUG_WARN,
      "InventraUsb: DMA ch %u ep 0x%02x stuck: CFG 0x%08x ADDR 0x%08x BC 0x%x RBC 0x%x INTE 0x%x INTS 0x%x TXCSR 0x%04x RXCSR 0x%04x RXCOUNT %u\n",
      (UINT32)Ch,
      (UINT32)(EP_NUMBER (Ep) | (EP_IS_IN (Ep) ? 0x80 : 0)),
      MmioRead32 (M->Base + SUNXI_DMA_CFG (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_ADDR (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_BC (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_RESIDUAL (Ch)),
      MmioRead32 (M->Base + SUNXI_DMA_INTE),
      MmioRead32 (M->Base + SUNXI_DMA_INTS),
      R16 (M, TxCsr),
      R16 (M, RxCsr),
      R16 (M, RxCount)
      ));
  }

  return FALSE;
}

/**
  Stop the channel of Ep (done or not), account what it moved and put the
  endpoint back to PIO. Index selected.
**/
STATIC
VOID
DmaFinish (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  MUSB_FN_EP  *FnEp;
  UINTN       Ch;
  UINTN       Moved;
  UINT32      Residual;

  FnEp = &M->FnEp[Ep];
  if (!FnEp->DmaActive) {
    return;
  }

  Ch = DmaChannel (Ep);
  MmioAnd32 (M->Base + SUNXI_DMA_CFG (Ch), ~(UINT32)SUNXI_DMA_CFG_START);
  Residual = MmioRead32 (M->Base + SUNXI_DMA_RESIDUAL (Ch));
  MmioWrite32 (M->Base + SUNXI_DMA_INTS, 1U << Ch);
  MmioAnd32 (M->Base + SUNXI_DMA_INTE, ~(1U << Ch));
  DmaEndpointMode (M, Ep, FALSE);

  Moved = (Residual <= FnEp->DmaLength) ? (FnEp->DmaLength - Residual) : 0;
  if (!EP_IS_IN (Ep) && (Moved != 0)) {
    InvalidateDataCacheRange (FnEp->Buffer + FnEp->Offset, Moved);
  }

  FnEp->Offset   += Moved;
  FnEp->DmaActive = FALSE;
  FnEp->DmaLength = 0;

  DEBUG_CODE_BEGIN ();
  UINT64  Now;

  //
  // Throughput: time inside DMA transfers vs. between them.
  //
  Now          = GetPerformanceCounter ();
  mDmaTicks   += Now - mDmaStartTick[Ch];
  mDmaBytes   += Moved;
  mDmaCount++;
  mDmaLastEnd  = Now;
  if (mDmaBytes >= SIZE_64MB) {
    DEBUG ((
      DEBUG_INFO,
      "InventraUsb: DMA %lu transfers, %lu KiB: in DMA %lu us, between %lu us\n",
      mDmaCount,
      mDmaBytes / SIZE_1KB,
      DivU64x32 (GetTimeInNanoSecond (mDmaTicks), 1000),
      DivU64x32 (GetTimeInNanoSecond (mGapTicks), 1000)
      ));
    mDmaTicks = 0;
    mGapTicks = 0;
    mDmaBytes = 0;
    mDmaCount = 0;
  }

  DEBUG_CODE_END ();
}

STATIC
VOID
AbortEp (
  IN MUSB     *M,
  IN UINTN    Ep,
  IN BOOLEAN  Notify
  )
{
  if (!M->FnEp[Ep].Queued) {
    return;
  }

  if (M->Running && M->FnEp[Ep].Enabled) {
    W8 (M, Index, EP_NUMBER (Ep));
    DmaFinish (M, Ep);
    FlushFifo (M, Ep);
    W8 (M, Index, 0);
  } else {
    M->FnEp[Ep].DmaActive = FALSE;
  }

  CompleteEp (M, Ep, UsbTransferStatusAborted, Notify);
}

/**
  Stall or un-stall a configured endpoint. A transfer in progress stays
  queued and restarts from its first byte once the endpoint is un-stalled.
**/
STATIC
VOID
SetHalt (
  IN MUSB     *M,
  IN UINTN    Ep,
  IN BOOLEAN  Halt
  )
{
  MUSB_FN_EP  *FnEp;

  FnEp = &M->FnEp[Ep];
  W8 (M, Index, EP_NUMBER (Ep));
  DmaFinish (M, Ep);
  FlushFifo (M, Ep);
  if (EP_IS_IN (Ep)) {
    W16 (M, TxCsr, Halt ? (TXCSR_MODE | TXCSR_SENDSTALL) : (TXCSR_MODE | TXCSR_CLRDATATOG));
  } else {
    W16 (M, RxCsr, Halt ? RXCSR_SENDSTALL : RXCSR_CLRDATATOG);
  }

  W8 (M, Index, 0);
  FnEp->Stalled = Halt;
  if (FnEp->Queued) {
    RewindEp (FnEp);
  }
}

/**
  Load the IN transfer of Ep into the FIFO, a bounded number of packets;
  complete it once everything has left the FIFO.
**/
STATIC
VOID
TxService (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  MUSB_FN_EP  *FnEp;
  UINT16      Csr;
  UINTN       Chunk;
  UINTN       Packets;
  UINTN       Waited;
  UINTN       Left;

  FnEp = &M->FnEp[Ep];
  W8 (M, Index, EP_NUMBER (Ep));

  //
  // Whole max packets by DMA (AutoSet sends each one), the rest and the
  // zero-length packet by PIO below; the transfer completes there once the
  // FIFO has drained.
  //
  if (FnEp->DmaActive) {
    if (!DmaDone (M, Ep)) {
      W8 (M, Index, 0);
      return;
    }

    DmaFinish (M, Ep);
  }

  Left = FnEp->Length - FnEp->Offset;
  if (DmaUsable (M, Ep, FnEp, Left)) {
    //
    // Another IN endpoint sending while the channel runs makes it lose a
    // request (UAS: the status pipe): start once the others have drained.
    //
    if (OtherTxPending (M, Ep)) {
      W8 (M, Index, 0);
      return;
    }

    DmaStart (M, Ep, MIN (Left - (Left % FnEp->MaxPacket), (UINTN)SUNXI_DMA_MAX_BYTES));
    W8 (M, Index, 0);
    return;
  }

  for (Packets = 0, Waited = 0; FnEp->Queued && (Packets < FN_PACKETS_PER_SERVICE); ) {
    Csr = R16 (M, TxCsr);
    if (((Csr & TXCSR_TXPKTRDY) != 0) || ((FnEp->Offset == FnEp->Length) && !FnEp->ZlpPending)) {
      //
      // FIFO full, or all loaded: done once it has drained.
      //
      if (((Csr & (TXCSR_TXPKTRDY | TXCSR_FIFONOTEMPTY)) == 0) && (FnEp->Offset == FnEp->Length) && !FnEp->ZlpPending) {
        CompleteEp (M, Ep, UsbTransferStatusComplete, TRUE);
        break;
      }

      if (Waited >= FN_SPIN_US) {
        break;
      }

      MicroSecondDelay (1);
      Waited++;
      continue;
    }

    Chunk = MIN (FnEp->Length - FnEp->Offset, (UINTN)FnEp->MaxPacket);
    WriteFifo (M, EP_NUMBER (Ep), FnEp->Buffer + FnEp->Offset, Chunk);
    FnEp->Offset += Chunk;
    if (Chunk == 0) {
      FnEp->ZlpPending = FALSE;                // this is the zero-length packet
    }

    Csr = (Csr | TXCSR_WZC_BITS | TXCSR_TXPKTRDY) & ~(UINT16)(TXCSR_UNDERRUN | TXCSR_FLUSHFIFO | TXCSR_CLRDATATOG);
    W16 (M, TxCsr, Csr);
    Packets++;
    Waited = 0;
  }

  W8 (M, Index, 0);
}

/**
  Move received packets of Ep into the client's buffer, a bounded number
  per call; a short packet or a full buffer completes the transfer.
**/
STATIC
VOID
RxService (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  MUSB_FN_EP  *FnEp;
  UINT16      Csr;
  UINTN       Count;
  UINTN       Take;
  UINTN       Packets;
  UINTN       Waited;
  UINT8       Discard[FN_FIFO_SIZE];
  UINTN       Left;
  BOOLEAN     ShortWaiting;

  FnEp = &M->FnEp[Ep];
  W8 (M, Index, EP_NUMBER (Ep));

  //
  // Whole max packets by DMA (AutoClear frees each one). The DMA takes no
  // short packet: one at the head of the FIFO ends the DMA part early and
  // goes by PIO below, like the rest of the transfer.
  //
  Csr          = R16 (M, RxCsr);
  ShortWaiting = ((Csr & RXCSR_RXPKTRDY) != 0) && (R16 (M, RxCount) < FnEp->MaxPacket);
  if (FnEp->DmaActive) {
    if (!DmaDone (M, Ep) && !ShortWaiting) {
      W8 (M, Index, 0);
      return;
    }

    DmaFinish (M, Ep);
    if (FnEp->Offset == FnEp->Length) {
      CompleteEp (M, Ep, UsbTransferStatusComplete, TRUE);
      W8 (M, Index, 0);
      return;
    }
  }

  //
  // As the vendor driver does, a channel starts only on a full packet
  // already in the FIFO, never armed idle: an idle armed RX channel stalls
  // the other channels of the inner DMA (bulk IN stuck with residual = BC).
  //
  Csr  = R16 (M, RxCsr);
  Left = FnEp->Length - FnEp->Offset;
  if (((Csr & RXCSR_RXPKTRDY) != 0) && (R16 (M, RxCount) == FnEp->MaxPacket) && DmaUsable (M, Ep, FnEp, Left)) {
    DmaStart (M, Ep, MIN (Left - (Left % FnEp->MaxPacket), (UINTN)SUNXI_DMA_MAX_BYTES));
    W8 (M, Index, 0);
    return;
  }

  for (Packets = 0, Waited = 0; FnEp->Queued && (Packets < FN_PACKETS_PER_SERVICE); ) {
    Csr = R16 (M, RxCsr);
    if ((Csr & RXCSR_RXPKTRDY) == 0) {
      if ((Packets == 0) || (Waited >= FN_SPIN_US)) {
        break;
      }

      MicroSecondDelay (1);
      Waited++;
      continue;
    }

    Count = R16 (M, RxCount);
    Take  = MIN (Count, FnEp->Length - FnEp->Offset);
    ReadFifo (M, EP_NUMBER (Ep), FnEp->Buffer + FnEp->Offset, Take);
    if (Count > Take) {
      ReadFifo (M, EP_NUMBER (Ep), Discard, MIN (Count - Take, sizeof (Discard)));   // more than asked for
    }

    FnEp->Offset += Take;
    W16 (M, RxCsr, (Csr | RXCSR_WZC_BITS) & ~(UINT16)(RXCSR_RXPKTRDY | RXCSR_FLUSHFIFO | RXCSR_CLRDATATOG));
    Packets++;
    Waited = 0;
    if ((Count < FnEp->MaxPacket) || (FnEp->Offset == FnEp->Length)) {
      CompleteEp (M, Ep, UsbTransferStatusComplete, TRUE);
    }
  }

  W8 (M, Index, 0);
}

VOID
InventraUsbFnService (
  IN MUSB  *M
  )
{
  UINTN       Ep;
  MUSB_FN_EP  *FnEp;

  for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
    FnEp = &M->FnEp[Ep];
    if (FnEp->Queued && FnEp->Enabled && !FnEp->Stalled) {
      //
      // CPU access to an endpoint FIFO while an inner DMA channel runs
      // makes the channel lose requests: it stops with its last burst
      // undelivered (UAS: command and status pipes beside the data
      // pipe). Other endpoints wait for the channel.
      //
      if (!FnEp->DmaActive && DmaBusy (M)) {
        continue;
      }

      if (EP_IS_IN (Ep)) {
        TxService (M, Ep);
      } else {
        RxService (M, Ep);
      }
    }
  }
}

VOID
InventraUsbFnSetupFifos (
  IN MUSB  *M
  )
{
  UINTN       Ep;
  UINT16      Address;
  UINT8       Size;
  MUSB_FN_EP  *FnEp;

  Address = FIFO_EP0_BYTES;
  Size    = (UINT8)(FIFOSZ (FN_FIFO_SIZE) | (M->FnDoubleBuffered ? FIFOSZ_DPB : 0));
  for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
    FnEp = &M->FnEp[Ep];
    if (!FnEp->Defined) {
      continue;
    }

    FnEp->FifoAddress    = Address;
    FnEp->DoubleBuffered = M->FnDoubleBuffered;
    Address             += FN_FIFO_SIZE * (M->FnDoubleBuffered ? 2 : 1);
    W8 (M, Index, EP_NUMBER (Ep));
    if (EP_IS_IN (Ep)) {
      W8 (M, TxFifoSz, Size);
      W16 (M, TxFifoAdd, FnEp->FifoAddress / 8);
    } else {
      W8 (M, RxFifoSz, Size);
      W16 (M, RxFifoAdd, FnEp->FifoAddress / 8);
    }
  }

  W8 (M, Index, 0);
}

/**
  Set wMaxPacketSize of every endpoint descriptor served to the host, and
  the endpoints' own, for the connected speed.
**/
STATIC
VOID
PatchMaxPacket (
  IN MUSB    *M,
  IN UINT16  MaxPacket
  )
{
  UINTN                    Offset;
  UINTN                    Total;
  USB_ENDPOINT_DESCRIPTOR  *EpDesc;
  UINTN                    Ep;

  Total = ((USB_CONFIG_DESCRIPTOR *)M->FnConfig)->TotalLength;
  for (Offset = 0; (Offset + 2 <= Total) && (M->FnConfig[Offset] != 0); Offset += M->FnConfig[Offset]) {
    if (M->FnConfig[Offset + 1] == USB_DESC_TYPE_ENDPOINT) {
      EpDesc                = (USB_ENDPOINT_DESCRIPTOR *)&M->FnConfig[Offset];
      EpDesc->MaxPacketSize = MaxPacket;
    }
  }

  for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
    if (M->FnEp[Ep].Defined) {
      M->FnEp[Ep].MaxPacket = MaxPacket;
    }
  }
}

STATIC
BOOLEAN
InCurrentSetting (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  MUSB_FN_EP  *FnEp;

  FnEp = &M->FnEp[Ep];
  return FnEp->Defined && ((FnEp->AltSettings & (1U << M->FnAltSetting[FnEp->Interface])) != 0);
}

/**
  Initialise the endpoints of Interface's current alternate setting (all
  interfaces: MAX_UINTN): max packet, FIFO flushed, data toggle reset.
**/
STATIC
VOID
EnableEndpoints (
  IN MUSB   *M,
  IN UINTN  Interface
  )
{
  UINTN       Ep;
  MUSB_FN_EP  *FnEp;

  for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
    FnEp = &M->FnEp[Ep];
    if (!InCurrentSetting (M, Ep) || ((Interface != MAX_UINTN) && (FnEp->Interface != Interface))) {
      continue;
    }

    W8 (M, Index, EP_NUMBER (Ep));
    FlushFifo (M, Ep);
    if (EP_IS_IN (Ep)) {
      W16 (M, TxMaxP, FnEp->MaxPacket);
      W16 (M, TxCsr, TXCSR_MODE | TXCSR_CLRDATATOG);
    } else {
      W16 (M, RxMaxP, FnEp->MaxPacket);
      W16 (M, RxCsr, RXCSR_CLRDATATOG);
    }

    W8 (M, Index, 0);
    FnEp->Enabled = TRUE;
    FnEp->Stalled = FALSE;
    if (FnEp->Queued) {
      RewindEp (FnEp);
    }
  }
}

/**
  Disable the endpoints of Interface (all interfaces: MAX_UINTN), their
  transfers aborted (with a message).
**/
STATIC
VOID
DisableEndpoints (
  IN MUSB   *M,
  IN UINTN  Interface
  )
{
  UINTN       Ep;
  MUSB_FN_EP  *FnEp;

  for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
    FnEp = &M->FnEp[Ep];
    if ((Interface != MAX_UINTN) && (!FnEp->Defined || (FnEp->Interface != Interface))) {
      continue;
    }

    AbortEp (M, Ep, TRUE);
    FnEp->Enabled = FALSE;
    FnEp->Stalled = FALSE;
  }
}

EFI_STATUS
InventraUsbFnConfigure (
  IN MUSB  *M
  )
{
  if (!M->Configured) {
    ZeroMem (M->FnAltSetting, sizeof (M->FnAltSetting));
    EnableEndpoints (M, MAX_UINTN);
    M->Configured = TRUE;
    DEBUG ((DEBUG_INFO, "InventraUsb: UsbFn configured (%a speed)\n", M->HighSpeed ? "high" : "full"));
  }

  return EFI_SUCCESS;
}

VOID
InventraUsbFnUnconfigure (
  IN MUSB  *M
  )
{
  DisableEndpoints (M, MAX_UINTN);
  ZeroMem (M->FnAltSetting, sizeof (M->FnAltSetting));
}

STATIC
EFI_STATUS
SetInterface (
  IN MUSB    *M,
  IN UINT16  Interface,
  IN UINT16  AltSetting
  )
{
  if (!M->Configured || (Interface >= FN_MAX_INTERFACES) || (AltSetting >= FN_MAX_ALT_SETTINGS) ||
      ((M->FnAltSettings[Interface] & (1U << AltSetting)) == 0))
  {
    return EFI_INVALID_PARAMETER;
  }

  DisableEndpoints (M, Interface);
  M->FnAltSetting[Interface] = (UINT8)AltSetting;
  EnableEndpoints (M, Interface);
  DEBUG ((DEBUG_INFO, "InventraUsb: UsbFn interface %u: alternate setting %u\n", Interface, AltSetting));
  return EFI_SUCCESS;
}

INTN
InventraUsbFnGetInterface (
  IN  MUSB    *M,
  IN  UINT16  Interface,
  OUT UINT8   *Buffer
  )
{
  if (!M->Configured || (Interface >= FN_MAX_INTERFACES) || (M->FnAltSettings[Interface] == 0)) {
    return -1;
  }

  Buffer[0] = M->FnAltSetting[Interface];
  return 1;
}

VOID
InventraUsbFnHostHalt (
  IN MUSB     *M,
  IN UINTN    Ep,
  IN BOOLEAN  Halt
  )
{
  if ((Ep < FN_EP_COUNT) && M->FnEp[Ep].Enabled) {
    SetHalt (M, Ep, Halt);
  }
}

BOOLEAN
InventraUsbFnHalted (
  IN MUSB   *M,
  IN UINTN  Ep
  )
{
  return (Ep < FN_EP_COUNT) && M->FnEp[Ep].Stalled;
}

//
// Control endpoint (TPL_NOTIFY, Index 0)
//
STATIC
VOID
Ep0Stall (
  IN MUSB  *M
  )
{
  W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_SENDSTALL);
  M->Ep0State      = Ep0Idle;
  M->Ep0ClientData = FALSE;
}

BOOLEAN
InventraUsbFnForwardSetup (
  IN MUSB                *M,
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
    if ((Request->Length != 0) || EFI_ERROR (SetInterface (M, Request->Index, Request->Value))) {
      Ep0Stall (M);
      return TRUE;
    }
  } else if (((Request->RequestType & 0x60) == 0) &&
             ((Request->Length == 0) || ((Request->RequestType & USB_ENDPOINT_DIR_IN) != 0)) &&
             ((Request->Request != USB_REQ_GET_DESCRIPTOR) ||
              (Type == USB_DESC_TYPE_DEVICE) || (Type == USB_DESC_TYPE_CONFIG) || (Type == 0x06)))
  {
    return FALSE;                                // standard, the core's
  }

  M->Ep0Request    = *Request;
  M->Ep0Delivered  = FALSE;
  M->Ep0ClientData = FALSE;
  M->Ep0State      = Ep0WaitClient;
  M->Ep0MsgSlot    = M->FnMsgTail;
  if (!QueueMessage (M, EfiUsbMsgSetupPacket, Request, sizeof (EFI_USB_DEVICE_REQUEST))) {
    Ep0Stall (M);
  }

  return TRUE;
}

STATIC
VOID
Ep0Completion (
  IN MUSB   *M,
  IN UINTN  Bytes
  )
{
  EFI_USBFN_TRANSFER_RESULT  Result;

  M->Ep0ClientData        = FALSE;
  Result.BytesTransferred = Bytes;
  Result.TransferStatus   = UsbTransferStatusComplete;
  Result.EndpointIndex    = 0;
  Result.Direction        = M->Ep0DataIn ? EfiUsbEndpointDirectionDeviceTx : EfiUsbEndpointDirectionDeviceRx;
  Result.Buffer           = M->Ep0ClientBuffer;
  QueueMessage (M, M->Ep0DataIn ? EfiUsbMsgEndpointStatusChangedTx : EfiUsbMsgEndpointStatusChangedRx, &Result, sizeof (Result));
}

VOID
InventraUsbFnEp0Interrupt (
  IN MUSB    *M,
  IN UINT16  Csr
  )
{
  UINTN  Count;
  UINTN  Take;

  if (M->Ep0State != Ep0Rx) {
    if (M->Ep0ClientData && M->Ep0DataIn) {
      Ep0Completion (M, M->Ep0Length);           // status stage of an IN data stage over
    }

    return;
  }

  //
  // OUT data stage packet.
  //
  Count = R16 (M, RxCount);
  Take  = MIN (Count, M->Ep0Length - M->Ep0Offset);
  ReadFifo (M, 0, M->Ep0Buffer + M->Ep0Offset, Take);
  M->Ep0Offset += Take;
  if ((M->Ep0Offset == M->Ep0Length) || (Count < EP0_MAX_PACKET)) {
    W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_DATAEND);
    M->Ep0State = Ep0Status;
    Take        = MIN (M->Ep0Offset, M->Ep0ClientLength);
    CopyMem (M->Ep0ClientBuffer, M->Ep0Buffer, Take);
    Ep0Completion (M, Take);
  } else {
    W16 (M, TxCsr, CSR0_SVDRXPKTRDY);
  }
}

/**
  The client's answer to the setup packet: data stage or acceptance.
  TPL_NOTIFY.
**/
STATIC
EFI_STATUS
Ep0Transfer (
  IN     MUSB                          *M,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  )
{
  USB_DEVICE_REQUEST  *Request;
  BOOLEAN             DataIn;

  if (!M->Running || (M->Ep0State != Ep0WaitClient)) {
    return EFI_NOT_READY;
  }

  Request = &M->Ep0Request;
  W8 (M, Index, 0);
  if (Request->Length == 0) {
    if (*BufferSize != 0) {
      return EFI_INVALID_PARAMETER;
    }

    W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_DATAEND);
    M->Ep0State = Ep0Status;
    return EFI_SUCCESS;
  }

  DataIn = (Request->RequestType & USB_ENDPOINT_DIR_IN) != 0;
  if (DataIn != (Direction == EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  M->Ep0DataIn       = DataIn;
  M->Ep0ClientBuffer = Buffer;
  M->Ep0ClientData   = TRUE;
  M->Ep0Offset       = 0;
  if (!DataIn) {
    if (Request->Length > EP0_BUFFER_SIZE) {
      Ep0Stall (M);
      return EFI_BAD_BUFFER_SIZE;
    }

    M->Ep0Length       = Request->Length;
    M->Ep0ClientLength = MIN (*BufferSize, Request->Length);
    M->Ep0State        = Ep0Rx;
    W16 (M, TxCsr, CSR0_SVDRXPKTRDY);
    return EFI_SUCCESS;
  }

  M->Ep0Length = MIN (MIN (*BufferSize, Request->Length), EP0_BUFFER_SIZE);
  M->Ep0Zlp    = (M->Ep0Length < Request->Length);   // short answer: end it explicitly
  CopyMem (M->Ep0Buffer, Buffer, M->Ep0Length);
  M->Ep0State = Ep0Tx;
  W16 (M, TxCsr, CSR0_SVDRXPKTRDY);
  Ep0SendChunk (M);
  return EFI_SUCCESS;
}

//
// Bus events
//
VOID
InventraUsbFnBusEvent (
  IN MUSB   *M,
  IN UINT8  Usb
  )
{
  EFI_USB_BUS_SPEED  Speed;

  if ((Usb & INTRUSB_DISCONNECT) != 0) {
    if (M->FnAttached) {
      M->FnAttached = FALSE;
      QueueMessage (M, EfiUsbMsgBusEventDetach, NULL, 0);
    }

    M->FnSuspended   = FALSE;
    M->Ep0ClientData = FALSE;
  }

  if ((Usb & INTRUSB_RESET) != 0) {
    if (!M->FnAttached) {
      M->FnAttached = TRUE;
      QueueMessage (M, EfiUsbMsgBusEventAttach, NULL, 0);
    }

    M->FnSuspended   = FALSE;
    M->Ep0ClientData = FALSE;                    // BusReset put endpoint 0 back to idle
    QueueMessage (M, EfiUsbMsgBusEventReset, NULL, 0);
    Speed = M->HighSpeed ? UsbBusSpeedHigh : UsbBusSpeedFull;
    PatchMaxPacket (M, M->HighSpeed ? FN_FIFO_SIZE : 64);
    QueueMessage (M, EfiUsbMsgBusEventSpeed, &Speed, sizeof (Speed));
  }

  if (((Usb & INTRUSB_SUSPEND) != 0) && M->FnAttached && !M->FnSuspended) {
    M->FnSuspended = TRUE;
    QueueMessage (M, EfiUsbMsgBusEventSuspend, NULL, 0);
  }

  if (((Usb & INTRUSB_RESUME) != 0) && M->FnSuspended) {
    M->FnSuspended = FALSE;
    QueueMessage (M, EfiUsbMsgBusEventResume, NULL, 0);
  }
}

VOID
InventraUsbFnDumpQueued (
  IN MUSB  *M
  )
{
  DEBUG_CODE_BEGIN ();
  UINTN  Ep;

  {
    for (Ep = 2; Ep < FN_EP_COUNT; Ep++) {
      if (!M->FnEp[Ep].Queued) {
        continue;
      }

      W8 (M, Index, EP_NUMBER (Ep));
      DEBUG ((
        DEBUG_WARN,
        "InventraUsb: reset with ep 0x%02x queued: en %u stall %u len 0x%lx off 0x%lx dma %u/0x%lx polls %u CFG 0x%08x RBC 0x%x INTS 0x%x TXCSR 0x%04x RXCSR 0x%04x RXCOUNT %u\n",
        (UINT32)(EP_NUMBER (Ep) | (EP_IS_IN (Ep) ? 0x80 : 0)),
        M->FnEp[Ep].Enabled,
        M->FnEp[Ep].Stalled,
        (UINT64)M->FnEp[Ep].Length,
        (UINT64)M->FnEp[Ep].Offset,
        M->FnEp[Ep].DmaActive,
        (UINT64)M->FnEp[Ep].DmaLength,
        M->FnEp[Ep].DmaPolls,
        M->FnInnerDma ? MmioRead32 (M->Base + SUNXI_DMA_CFG (DmaChannel (Ep))) : 0,
        M->FnInnerDma ? MmioRead32 (M->Base + SUNXI_DMA_RESIDUAL (DmaChannel (Ep))) : 0,
        M->FnInnerDma ? MmioRead32 (M->Base + SUNXI_DMA_INTS) : 0,
        R16 (M, TxCsr),
        R16 (M, RxCsr),
        R16 (M, RxCount)
        ));
    }

    W8 (M, Index, 0);
  }
  DEBUG_CODE_END ();
}

VOID
InventraUsbFnDetach (
  IN MUSB  *M
  )
{
  InventraUsbFnUnconfigure (M);
  M->Ep0State = Ep0Idle;
  InventraUsbFnBusEvent (M, INTRUSB_DISCONNECT);
}

//
// EFI_USBFN_IO_PROTOCOL
//
STATIC
EFI_STATUS
EFIAPI
FnDetectPort (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  OUT EFI_USBFN_PORT_TYPE    *PortType
  )
{
  if ((This == NULL) || (PortType == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (!IsPeripheral (MUSB_FROM_USBFN (This))) {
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
  MUSB                     *M;
  EFI_USB_CONFIG_INFO      *ConfigInfo;
  EFI_USB_INTERFACE_INFO   *IfInfo;
  USB_ENDPOINT_DESCRIPTOR  *EpDesc;
  USB_CONFIG_DESCRIPTOR    *Config;
  MUSB_FN_EP               *FnEp;
  UINTN                    Length;
  UINTN                    If;
  UINTN                    Index;
  UINTN                    Ep;
  UINTN                    Used;
  UINT8                    Interface;
  UINT8                    Alt;
  UINT32                   FifoRam;
  EFI_TPL                  OldTpl;

  if ((This == NULL) || (DeviceInfo == NULL) || (DeviceInfo->DeviceDescriptor == NULL) ||
      (DeviceInfo->DeviceDescriptor->NumConfigurations != 1) || (DeviceInfo->ConfigInfoTable == NULL) ||
      (DeviceInfo->ConfigInfoTable[0] == NULL) || (DeviceInfo->ConfigInfoTable[0]->ConfigDescriptor == NULL))
  {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if (M->Owner != InventraUsbOwnerUsbFn) {
    return EFI_NOT_READY;
  }

  if (M->Started) {
    return EFI_ALREADY_STARTED;
  }

  for (Ep = 0; Ep < FN_EP_COUNT; Ep++) {
    M->FnEp[Ep].Defined     = FALSE;
    M->FnEp[Ep].AltSettings = 0;
  }

  ZeroMem (M->FnAltSettings, sizeof (M->FnAltSettings));
  ConfigInfo = DeviceInfo->ConfigInfoTable[0];
  Config     = (USB_CONFIG_DESCRIPTOR *)M->FnConfig;
  CopyMem (Config, ConfigInfo->ConfigDescriptor, sizeof (USB_CONFIG_DESCRIPTOR));
  Config->Length = sizeof (USB_CONFIG_DESCRIPTOR);
  Length         = sizeof (USB_CONFIG_DESCRIPTOR);
  if ((Config->NumInterfaces != 0) && (ConfigInfo->InterfaceInfoTable == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Configuration descriptor set as served to the host (conventions in
  // the file header), endpoint table.
  //
  Used = 0;
  for (If = 0; If < Config->NumInterfaces; If++) {
    IfInfo = ConfigInfo->InterfaceInfoTable[If];
    if ((IfInfo == NULL) || (IfInfo->InterfaceDescriptor == NULL) ||
        ((IfInfo->InterfaceDescriptor->NumEndpoints != 0) && (IfInfo->EndpointDescriptorTable == NULL)))
    {
      return EFI_INVALID_PARAMETER;
    }

    Interface = IfInfo->InterfaceDescriptor->InterfaceNumber;
    Alt       = IfInfo->InterfaceDescriptor->AlternateSetting;
    if ((Interface >= FN_MAX_INTERFACES) || (Alt >= FN_MAX_ALT_SETTINGS) || ((M->FnAltSettings[Interface] & (1U << Alt)) != 0)) {
      return EFI_INVALID_PARAMETER;
    }

    if (Length + sizeof (USB_INTERFACE_DESCRIPTOR) > FN_CONFIG_SIZE) {
      return EFI_OUT_OF_RESOURCES;
    }

    M->FnAltSettings[Interface] |= (UINT8)(1U << Alt);
    CopyMem (&M->FnConfig[Length], IfInfo->InterfaceDescriptor, sizeof (USB_INTERFACE_DESCRIPTOR));
    M->FnConfig[Length] = sizeof (USB_INTERFACE_DESCRIPTOR);
    Length             += sizeof (USB_INTERFACE_DESCRIPTOR);
    for (Index = 0; Index < IfInfo->InterfaceDescriptor->NumEndpoints; Index++) {
      EpDesc = IfInfo->EndpointDescriptorTable[Index];
      if ((EpDesc == NULL) || (EpDesc->Length < sizeof (USB_ENDPOINT_DESCRIPTOR))) {
        return EFI_INVALID_PARAMETER;
      }

      Ep = ((EpDesc->EndpointAddress & 0x0F) << 1) | (((EpDesc->EndpointAddress & USB_ENDPOINT_DIR_IN) != 0) ? 1 : 0);
      if ((Ep < 2) || ((EpDesc->Attributes & USB_ENDPOINT_TYPE_MASK) != USB_ENDPOINT_BULK) ||
          ((M->InventraUsb->Endpoints != 0) && (EP_NUMBER (Ep) >= M->InventraUsb->Endpoints)))
      {
        DEBUG ((DEBUG_ERROR, "InventraUsb: UsbFn endpoint 0x%02x: only bulk endpoints 1 .. %u are supported\n",
          EpDesc->EndpointAddress, M->InventraUsb->Endpoints - 1));
        return EFI_UNSUPPORTED;
      }

      FnEp = &M->FnEp[Ep];
      if (FnEp->Defined && ((FnEp->Interface != Interface) || ((FnEp->AltSettings & (1U << Alt)) != 0))) {
        return EFI_INVALID_PARAMETER;
      }

      if (Length + EpDesc->Length > FN_CONFIG_SIZE) {
        return EFI_OUT_OF_RESOURCES;
      }

      if (!FnEp->Defined) {
        Used++;
      }

      FnEp->Defined      = TRUE;
      FnEp->Interface    = Interface;
      FnEp->AltSettings |= (UINT8)(1U << Alt);
      FnEp->MaxPacket    = FN_FIFO_SIZE;
      CopyMem (&M->FnConfig[Length], EpDesc, EpDesc->Length);
      M->FnConfig[Length] = sizeof (USB_ENDPOINT_DESCRIPTOR);
      Length             += EpDesc->Length;
    }
  }

  for (Interface = 0, Config->NumInterfaces = 0; Interface < FN_MAX_INTERFACES; Interface++) {
    if (M->FnAltSettings[Interface] != 0) {
      if ((M->FnAltSettings[Interface] & BIT0) == 0) {
        return EFI_INVALID_PARAMETER;            // no alternate setting 0
      }

      Config->NumInterfaces++;
    }
  }

  Config->TotalLength = (UINT16)Length;
  PatchMaxPacket (M, FN_FIFO_SIZE);

  //
  // FIFO RAM: endpoint 0, then one FIFO per endpoint used, double buffered
  // if they all fit (size unknown: single).
  //
  FifoRam             = M->InventraUsb->FifoRamSize;
  M->FnDoubleBuffered = (FifoRam != 0) && (FIFO_EP0_BYTES + Used * 2 * FN_FIFO_SIZE <= FifoRam);
  if ((FifoRam != 0) && (FIFO_EP0_BYTES + Used * FN_FIFO_SIZE > FifoRam)) {
    DEBUG ((DEBUG_ERROR, "InventraUsb: UsbFn: %u endpoint FIFOs do not fit in %u bytes of FIFO RAM\n", Used, FifoRam));
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (&M->FnDeviceDescriptor, DeviceInfo->DeviceDescriptor, sizeof (USB_DEVICE_DESCRIPTOR));
  M->FnDeviceDescriptor.Length         = sizeof (USB_DEVICE_DESCRIPTOR);
  M->FnDeviceDescriptor.MaxPacketSize0 = EP0_MAX_PACKET;
  M->FnConfigs[0]                      = M->FnConfig;
  M->DeviceDescriptor                  = &M->FnDeviceDescriptor;
  M->Descriptors                       = M->FnConfigs;

  //
  // Connect now if the port is in the peripheral role; otherwise the role
  // poll does (FollowRole: Started).
  //
  OldTpl     = gBS->RaiseTPL (TPL_NOTIFY);
  M->Started = TRUE;
  if (IsPeripheral (M)) {
    ControllerStart (M);
  }

  gBS->RestoreTPL (OldTpl);
  StartTimers (M);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: UsbFn client started (VID 0x%04x PID 0x%04x, %u endpoints, FIFOs %a buffered)\n",
    (UINT64)M->Base, M->FnDeviceDescriptor.IdVendor, M->FnDeviceDescriptor.IdProduct, Used,
    M->FnDoubleBuffered ? "double" : "single"));
  return EFI_SUCCESS;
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
      if (BusSpeed == UsbBusSpeedSuper) {
        return EFI_INVALID_PARAMETER;
      }

      *MaxPacketSize = (BusSpeed == UsbBusSpeedLow) ? 8 : EP0_MAX_PACKET;
      return EFI_SUCCESS;

    case UsbEndpointBulk:
      if ((BusSpeed != UsbBusSpeedFull) && (BusSpeed != UsbBusSpeedHigh)) {
        return EFI_INVALID_PARAMETER;
      }

      *MaxPacketSize = (BusSpeed == UsbBusSpeedFull) ? 64 : FN_FIFO_SIZE;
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
  MUSB  *M;

  if ((This == NULL) || (Vid == NULL) || (Pid == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if ((M->Owner != InventraUsbOwnerUsbFn) || !M->Started) {
    return EFI_NOT_FOUND;
  }

  *Vid = M->FnDeviceDescriptor.IdVendor;
  *Pid = M->FnDeviceDescriptor.IdProduct;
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
  MUSB     *M;
  UINTN    Ep;
  EFI_TPL  OldTpl;

  if ((This == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if (M->Owner != InventraUsbOwnerUsbFn) {
    return EFI_NOT_READY;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (EndpointIndex == 0) {
    M->Ep0ClientData = FALSE;                    // the control transfer goes on without a message
  } else {
    Ep = PhysicalEp (EndpointIndex, Direction);
    AbortEp (M, Ep, FALSE);
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnGetEndpointStallState (
  IN  EFI_USBFN_IO_PROTOCOL         *This,
  IN  UINT8                         EndpointIndex,
  IN  EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  OUT BOOLEAN                       *State
  )
{
  if ((This == NULL) || (State == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  *State = (EndpointIndex != 0) && MUSB_FROM_USBFN (This)->FnEp[PhysicalEp (EndpointIndex, Direction)].Stalled;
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
  MUSB     *M;
  UINTN    Ep;
  EFI_TPL  OldTpl;

  if ((This == NULL) || (State == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx)) {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if (M->Owner != InventraUsbOwnerUsbFn) {
    return EFI_NOT_READY;
  }

  if (EndpointIndex == 0) {
    //
    // Refuse the request the client was given (the controller clears an
    // endpoint 0 stall by itself on the next SETUP).
    //
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    if (*State && M->Running && (M->Ep0State == Ep0WaitClient)) {
      W8 (M, Index, 0);
      Ep0Stall (M);
    }

    gBS->RestoreTPL (OldTpl);
    return EFI_SUCCESS;
  }

  Ep = PhysicalEp (EndpointIndex, Direction);
  if (!M->FnEp[Ep].Defined) {
    return EFI_INVALID_PARAMETER;
  }

  Drain (M);
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (M->Running && M->FnEp[Ep].Enabled) {
    SetHalt (M, Ep, *State);
  } else {
    M->FnEp[Ep].Stalled = FALSE;                 // SET_CONFIGURATION clears halts anyway
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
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
  MUSB         *M;
  EFI_TPL      OldTpl;
  MUSB_FN_MSG  *Msg;
  UINTN        Size;

  if ((This == NULL) || (Message == NULL) || (PayloadSize == NULL) || (Payload == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if (M->Owner != InventraUsbOwnerUsbFn) {
    return EFI_NOT_READY;
  }

  //
  // A setup packet the client took last time and did not answer.
  //
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (M->Running && (M->Ep0State == Ep0WaitClient) && M->Ep0Delivered) {
    W8 (M, Index, 0);
    if (M->Ep0Request.Length == 0) {
      W16 (M, TxCsr, CSR0_SVDRXPKTRDY | CSR0_DATAEND);
      M->Ep0State = Ep0Status;
    } else {
      DEBUG ((DEBUG_INFO, "InventraUsb: UsbFn: request %02x %02x not answered, stalled\n",
        M->Ep0Request.RequestType, M->Ep0Request.Request));
      Ep0Stall (M);
    }
  }

  gBS->RestoreTPL (OldTpl);

  Drain (M);

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (M->FnMsgHead == M->FnMsgTail) {
    gBS->RestoreTPL (OldTpl);
    *Message     = EfiUsbMsgNone;
    *PayloadSize = 0;
    return EFI_SUCCESS;
  }

  Msg  = &M->FnMsg[M->FnMsgHead];
  Size = MessagePayloadSize (Msg->Message);
  if (*PayloadSize < Size) {
    gBS->RestoreTPL (OldTpl);
    *PayloadSize = Size;
    return EFI_BUFFER_TOO_SMALL;
  }

  *Message     = Msg->Message;
  *PayloadSize = Size;
  CopyMem (Payload, &Msg->Payload, Size);
  if ((Msg->Message == EfiUsbMsgSetupPacket) && (M->FnMsgHead == M->Ep0MsgSlot)) {
    M->Ep0Delivered = TRUE;                      // the request endpoint 0 waits on, not an older one
  }

  M->FnMsgHead = (M->FnMsgHead + 1) % FN_MSG_QUEUE_SIZE;
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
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
  MUSB        *M;
  MUSB_FN_EP  *FnEp;
  UINTN       Ep;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  if ((This == NULL) || (BufferSize == NULL) || (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx) ||
      ((*BufferSize != 0) && (Buffer == NULL)))
  {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if ((M->Owner != InventraUsbOwnerUsbFn) || !M->Started) {
    return EFI_NOT_READY;
  }

  if (EndpointIndex == 0) {
    OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
    Status = Ep0Transfer (M, Direction, BufferSize, Buffer);
    gBS->RestoreTPL (OldTpl);
    return Status;
  }

  Ep   = PhysicalEp (EndpointIndex, Direction);
  FnEp = &M->FnEp[Ep];
  if (!FnEp->Defined || (*BufferSize > FN_MAX_TRANSFER)) {
    return EFI_INVALID_PARAMETER;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (FnEp->Queued) {
    gBS->RestoreTPL (OldTpl);
    return EFI_ALREADY_STARTED;
  }

  FnEp->Buffer = Buffer;
  FnEp->Length = *BufferSize;
  FnEp->Queued = TRUE;
  RewindEp (FnEp);
  if (M->Running && FnEp->Enabled && !FnEp->Stalled && !DmaBusy (M)) {
    if (EP_IS_IN (Ep)) {
      TxService (M, Ep);
    } else {
      RxService (M, Ep);
    }
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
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

STATIC
EFI_STATUS
EFIAPI
FnAllocateTransferBuffer (
  IN  EFI_USBFN_IO_PROTOCOL  *This,
  IN  UINTN                  Size,
  OUT VOID                   **Buffer
  )
{
  VOID   *Raw;
  UINTN  Aligned;

  if ((This == NULL) || (Buffer == NULL) || (Size == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Cache line aligned (inner DMA of OUT transfers), the pool block's
  // address kept in the word before the buffer.
  //
  if (Size > MAX_UINTN - SUNXI_DMA_ALIGN - sizeof (VOID *)) {
    return EFI_INVALID_PARAMETER;
  }

  Raw = AllocatePool (Size + SUNXI_DMA_ALIGN + sizeof (VOID *));
  if (Raw == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Aligned                    = ALIGN_VALUE ((UINTN)Raw + sizeof (VOID *), SUNXI_DMA_ALIGN);
  ((VOID **)Aligned)[-1]     = Raw;
  *Buffer                    = (VOID *)Aligned;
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
  if ((This == NULL) || (Buffer == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  FreePool (((VOID **)Buffer)[-1]);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FnStartController (
  IN EFI_USBFN_IO_PROTOCOL  *This
  )
{
  MUSB        *M;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;
  UINTN       Ep;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  M      = MUSB_FROM_USBFN (This);
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  if (M->Owner == InventraUsbOwnerUsbDevice) {
    Status = EFI_ACCESS_DENIED;                  // Fastboot runs it (and never lets go)
  } else if (M->Owner == InventraUsbOwnerUsbFn) {
    Status = EFI_ALREADY_STARTED;
  } else {
    M->Owner         = InventraUsbOwnerUsbFn;
    M->FnMsgHead     = 0;
    M->FnMsgTail     = 0;
    M->FnAttached    = FALSE;
    M->FnSuspended   = FALSE;
    M->Ep0ClientData = FALSE;
    for (Ep = 0; Ep < FN_EP_COUNT; Ep++) {
      M->FnEp[Ep].Defined = FALSE;
      M->FnEp[Ep].Enabled = FALSE;
      M->FnEp[Ep].Stalled = FALSE;
      M->FnEp[Ep].Queued  = FALSE;
    }

    Status = EFI_SUCCESS;
  }

  gBS->RestoreTPL (OldTpl);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: UsbFn StartController: %r\n", (UINT64)M->Base, Status));
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
FnStopController (
  IN EFI_USBFN_IO_PROTOCOL  *This
  )
{
  MUSB     *M;
  EFI_TPL  OldTpl;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  M = MUSB_FROM_USBFN (This);
  if (M->Owner != InventraUsbOwnerUsbFn) {
    return EFI_NOT_READY;
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  ControllerStop (M);                            // soft disconnect, transfers aborted
  M->Started   = FALSE;
  M->Owner     = InventraUsbOwnerNone;
  M->FnMsgHead = M->FnMsgTail;
  gBS->RestoreTPL (OldTpl);
  DEBUG ((DEBUG_INFO, "InventraUsb: 0x%lx: UsbFn client stopped\n", (UINT64)M->Base));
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
  if ((This == NULL) || (Buffer == NULL) || (EndpointIndex == 0) || (EndpointIndex > 15) ||
      (Direction > EfiUsbEndpointDirectionDeviceTx))
  {
    return EFI_INVALID_PARAMETER;
  }

  switch (PolicyType) {
    case EfiUsbPolicyZeroLengthTermination:
      if ((BufferSize != sizeof (BOOLEAN)) || (Direction != EfiUsbEndpointDirectionDeviceTx)) {
        return EFI_INVALID_PARAMETER;
      }

      MUSB_FROM_USBFN (This)->FnEp[PhysicalEp (EndpointIndex, Direction)].ZeroLength = *(BOOLEAN *)Buffer;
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
  UINTN  Size;

  if ((This == NULL) || (BufferSize == NULL) || (Buffer == NULL) || (EndpointIndex == 0) ||
      (EndpointIndex > 15) || (Direction > EfiUsbEndpointDirectionDeviceTx))
  {
    return EFI_INVALID_PARAMETER;
  }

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
      *(BOOLEAN *)Buffer = MUSB_FROM_USBFN (This)->FnEp[PhysicalEp (EndpointIndex, Direction)].ZeroLength;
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

EFI_STATUS
InventraUsbFnInstall (
  IN     MUSB        *M,
  IN OUT EFI_HANDLE  *Handle
  )
{
  MUSB_FN_PATH  *Path;
  UINTN         Ep;

  M->FnEp     = AllocateZeroPool (FN_EP_COUNT * sizeof (MUSB_FN_EP));
  M->FnMsg    = AllocateZeroPool (FN_MSG_QUEUE_SIZE * sizeof (MUSB_FN_MSG));
  M->FnConfig = AllocateZeroPool (FN_CONFIG_SIZE);
  Path        = AllocateCopyPool (sizeof (*Path), &mFnPathTemplate);
  if ((M->FnEp == NULL) || (M->FnMsg == NULL) || (M->FnConfig == NULL) || (Path == NULL)) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Ep = 0; Ep < FN_EP_COUNT; Ep++) {
    M->FnEp[Ep].MaxPacket = FN_FIFO_SIZE;
  }

  M->FnInnerDma = (M->InventraUsb->Quirks & MUSB_QUIRK_SUNXI_INNER_DMA) != 0;

  //
  // Device path VenHw (driver GUID, MMIO base): tells the controllers
  // apart in a UI.
  //
  CopyGuid (&Path->Vendor.Guid, &gEfiCallerIdGuid);
  Path->BaseAddress = M->Base;

  ((USB_CONFIG_DESCRIPTOR *)M->FnConfig)->TotalLength = sizeof (USB_CONFIG_DESCRIPTOR);
  CopyMem (&M->UsbFnIo, &mUsbFnIoTemplate, sizeof (M->UsbFnIo));
  return gBS->InstallMultipleProtocolInterfaces (Handle, &gEfiUsbFunctionIoProtocolGuid, &M->UsbFnIo, &gEfiDevicePathProtocolGuid, Path, NULL);
}
