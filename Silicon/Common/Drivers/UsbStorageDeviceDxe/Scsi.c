/** @file
  USB storage device: SCSI block commands on EFI_BLOCK_IO_PROTOCOL, shared
  by BOT and UAS. The medium keeps its own block size. READ / WRITE stream
  through the two data buffers once the transport accepts the data phase.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "UsbStorageDeviceDxe.h"

#define BE16(p)  SwapBytes16 (ReadUnaligned16 ((CONST UINT16 *)(p)))
#define BE32(p)  SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)(p)))
#define BE64(p)  SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)(p)))

STATIC
VOID
PutBe32 (
  OUT UINT8   *Buffer,
  IN  UINT32  Value
  )
{
  WriteUnaligned32 ((UINT32 *)Buffer, SwapBytes32 (Value));
}

VOID
SelectLun (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Index
  )
{
  STORAGE_LUN  *Lun;

  if ((Index == Dev->CurrentLun) || (Index >= Dev->LunCount)) {
    return;
  }

  //
  // CurrentLun is past the array until the first unit is selected.
  //
  if (Dev->CurrentLun < Dev->LunCount) {
    Lun           = &Dev->Luns[Dev->CurrentLun];
    Lun->SenseKey = Dev->SenseKey;
    Lun->Asc      = Dev->Asc;
    Lun->Ascq     = Dev->Ascq;
  }

  PrefetchDrop (Dev);                            // the buffers hold the other LUN's blocks

  Lun                = &Dev->Luns[Index];
  Dev->CurrentLun    = Index;
  Dev->MediaHandle   = Lun->MediaHandle;
  Dev->BlockIo       = Lun->BlockIo;
  Dev->BlockIo2      = Lun->BlockIo2;
  Dev->PassThru      = Lun->PassThru;
  CopyMem (Dev->PassThruTarget, Lun->PassThruTarget, sizeof (Dev->PassThruTarget));
  Dev->PassThruLun   = Lun->PassThruLun;
  Dev->FullPassThru  = Lun->FullPassThru;
  Dev->UnitBlockSize = Lun->BlockSize;
  Dev->ReadOnly      = Lun->ReadOnly;
  Dev->SenseKey      = Lun->SenseKey;
  Dev->Asc           = Lun->Asc;
  Dev->Ascq          = Lun->Ascq;
}

VOID
ScsiSetSense (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT8               Key,
  IN UINT8               Asc,
  IN UINT8               Ascq
  )
{
  Dev->SenseKey = Key;
  Dev->Asc      = Asc;
  Dev->Ascq     = Ascq;
}

VOID
ScsiGetSense (
  IN  USB_STORAGE_DEVICE  *Dev,
  OUT UINT8               *Buffer
  )
{
  ZeroMem (Buffer, STORAGE_SENSE_LENGTH);
  Buffer[0]  = 0x70;                             // current error, fixed format
  Buffer[2]  = Dev->SenseKey;
  Buffer[7]  = STORAGE_SENSE_LENGTH - 8;
  Buffer[12] = Dev->Asc;
  Buffer[13] = Dev->Ascq;
}

STATIC
STORAGE_RESULT
Fail (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT8               Key,
  IN UINT8               Asc
  )
{
  ScsiSetSense (Dev, Key, Asc, 0);
  return StorageResultFailed;
}

/**
  Space padded ASCII copy of a PCD string (INQUIRY identification).
**/
STATIC
VOID
PutAscii (
  OUT UINT8         *Buffer,
  IN  UINTN         Size,
  IN  CONST CHAR16  *String
  )
{
  UINTN  Index;

  SetMem (Buffer, Size, ' ');
  for (Index = 0; (Index < Size) && (String[Index] != L'\0'); Index++) {
    Buffer[Index] = (String[Index] < 0x7F) ? (UINT8)String[Index] : '?';
  }
}

STATIC
BOOLEAN
MediumReady (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  if (Dev->Luns[Dev->CurrentLun].Ejected || !Dev->BlockIo->Media->MediaPresent) {
    ScsiSetSense (Dev, EFI_SCSI_SK_NOT_READY, EFI_SCSI_ASC_NO_MEDIA, 0);
    return FALSE;
  }

  return TRUE;
}

/**
  @retval TRUE  Lba .. Lba + Blocks - 1 is on the medium.
**/
STATIC
BOOLEAN
InRange (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT64              Lba,
  IN UINT64              Blocks
  )
{
  UINT64  Count;

  Count = Dev->BlockIo->Media->LastBlock + 1;
  if ((Lba > Count) || (Blocks > Count - Lba)) {
    ScsiSetSense (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_LBA_OUT_OF_RANGE, 0);
    return FALSE;
  }

  return TRUE;
}

STATIC
STORAGE_RESULT
Inquiry (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_COMMAND     *Command,
  OUT UINTN               *Length
  )
{
  UINT8  *Cb;
  UINT8  *Data;
  UINTN  Serial;

  Cb   = Command->Cdb;
  Data = Dev->Small;
  ZeroMem (Data, 64);
  if ((Cb[1] & BIT0) != 0) {
    //
    // Vital product data: supported pages, unit serial number.
    //
    if (Cb[2] == 0x00) {
      Data[1] = 0x00;
      Data[3] = 2;
      Data[4] = 0x00;
      Data[5] = 0x80;
      *Length = 6;
    } else if (Cb[2] == 0x80) {
      Serial  = StrLen (Dev->Serial);
      Data[1] = 0x80;
      Data[3] = (UINT8)Serial;
      PutAscii (&Data[4], Serial, Dev->Serial);
      *Length = 4 + Serial;
    } else {
      return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_FIELD);
    }

    if (Command->Lun >= Dev->LunCount) {
      Data[0] = 0x7F;                            // no logical unit here
    }
  } else if (Cb[2] != 0) {
    return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_FIELD);
  } else {
    //
    // SCSI-2 over BOT (as Linux f_mass_storage: no LUN scan surprises),
    // SPC-4 over UAS (REPORT LUNS answered).
    //
    Data[0] = (Command->Lun >= Dev->LunCount) ? 0x7F : 0x00; // direct access block device / no logical unit
    Data[1] = 0x80;                              // removable
    Data[2] = (Dev->Transport == UsbStorageTransportUas) ? 0x06 : 0x02;
    Data[3] = 0x02;                              // response data format
    Data[4] = 36 - 5;
    PutAscii (&Data[8], 8, STORAGE_MANUFACTURER);
    PutAscii (&Data[16], 16, STORAGE_PRODUCT);
    CopyMem (&Data[32], "1.00", 4);
    *Length = 36;
  }

  *Length = MIN (*Length, BE16 (&Cb[3]));
  return StorageResultPassed;
}

STATIC
STORAGE_RESULT
RequestSense (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT8               *Cb,
  OUT UINTN               *Length
  )
{
  ScsiGetSense (Dev, Dev->Small);
  *Length = MIN (STORAGE_SENSE_LENGTH, (UINTN)Cb[4]);
  ScsiSetSense (Dev, EFI_SCSI_SK_NO_SENSE, 0, 0);
  return StorageResultPassed;
}

STATIC
STORAGE_RESULT
ReportLuns (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT8               *Cb,
  OUT UINTN               *Length
  )
{
  UINTN  Index;

  //
  // LUNs 0 .. LunCount - 1, peripheral device addressing (byte 1).
  //
  ZeroMem (Dev->Small, 8 + 8 * Dev->LunCount);
  PutBe32 (Dev->Small, (UINT32)(8 * Dev->LunCount));
  for (Index = 0; Index < Dev->LunCount; Index++) {
    Dev->Small[8 + 8 * Index + 1] = (UINT8)Index;
  }

  *Length = MIN (8 + 8 * Dev->LunCount, (UINTN)BE32 (&Cb[6]));
  return StorageResultPassed;
}

/**
  MODE SENSE (6) and (10): no block descriptor; mode page 0x08 (caching,
  write cache enabled: the host then sends SYNCHRONIZE CACHE, which
  flushes the medium) for page 0x08 and 0x3F.
**/
STATIC
STORAGE_RESULT
ModeSense (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT8               *Cb,
  OUT UINTN               *Length
  )
{
  UINT8    *Data;
  BOOLEAN  Ten;
  UINTN    Header;
  UINTN    Total;
  UINT8    Page;
  UINT8    Control;

  Data    = Dev->Small;
  Ten     = (Cb[0] == EFI_SCSI_OP_MODE_SEN10);
  Header  = Ten ? 8 : 4;
  Page    = Cb[2] & 0x3F;
  Control = Cb[2] >> 6;                          // 1: changeable values (none)
  if ((Page != 0x08) && (Page != 0x3F) && (Page != 0x00)) {
    return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_FIELD);
  }

  ZeroMem (Data, 64);
  Total = Header;
  if (Page != 0x00) {
    Data[Total]     = 0x08;
    Data[Total + 1] = 0x12;
    Data[Total + 2] = (Control == 1) ? 0 : BIT2; // WCE
    Total          += 20;
  }

  if (Ten) {
    Data[0] = (UINT8)((Total - 2) >> 8);
    Data[1] = (UINT8)(Total - 2);
    Data[3] = Dev->ReadOnly ? BIT7 : 0;
    *Length = MIN (Total, (UINTN)BE16 (&Cb[7]));
  } else {
    Data[0] = (UINT8)(Total - 1);
    Data[2] = Dev->ReadOnly ? BIT7 : 0;
    *Length = MIN (Total, (UINTN)Cb[4]);
  }

  return StorageResultPassed;
}

STATIC
STORAGE_RESULT
ReadCapacity (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT8               *Cb,
  OUT UINTN               *Length
  )
{
  EFI_BLOCK_IO_MEDIA  *Media;
  UINT8               *Data;
  UINT32              PerPhysical;

  if (!MediumReady (Dev)) {
    return StorageResultFailed;
  }

  Media = Dev->BlockIo->Media;
  Data  = Dev->Small;
  if (Cb[0] == EFI_SCSI_OP_READ_CAPACITY) {
    PutBe32 (&Data[0], (Media->LastBlock > MAX_UINT32) ? MAX_UINT32 : (UINT32)Media->LastBlock);
    PutBe32 (&Data[4], Media->BlockSize);
    *Length = 8;
    return StorageResultPassed;
  }

  if ((Cb[1] & 0x1F) != SCSI_SA_READ_CAPACITY16) {
    return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_CMD);
  }

  ZeroMem (Data, 32);
  WriteUnaligned64 ((UINT64 *)&Data[0], SwapBytes64 (Media->LastBlock));
  PutBe32 (&Data[8], Media->BlockSize);
  if (Dev->BlockIo->Revision >= EFI_BLOCK_IO_PROTOCOL_REVISION2) {
    PerPhysical = Media->LogicalBlocksPerPhysicalBlock;
    if ((PerPhysical > 1) && ((PerPhysical & (PerPhysical - 1)) == 0)) {
      Data[13] = (UINT8)HighBitSet32 (PerPhysical);
    }
  }

  *Length = MIN (32, (UINTN)BE32 (&Cb[10]));
  return StorageResultPassed;
}

STATIC
STORAGE_RESULT
ReadFormatCapacities (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT8               *Cb,
  OUT UINTN               *Length
  )
{
  EFI_BLOCK_IO_MEDIA  *Media;
  UINT8               *Data;
  UINT64              Blocks;

  if (!MediumReady (Dev)) {
    return StorageResultFailed;
  }

  Media  = Dev->BlockIo->Media;
  Data   = Dev->Small;
  Blocks = Media->LastBlock + 1;
  ZeroMem (Data, 12);
  Data[3] = 8;                                   // one capacity descriptor
  PutBe32 (&Data[4], (Blocks > MAX_UINT32) ? MAX_UINT32 : (UINT32)Blocks);
  PutBe32 (&Data[8], Media->BlockSize);
  Data[8] = 0x02;                                // formatted media (over the top byte of the length)
  *Length = MIN (12, (UINTN)BE16 (&Cb[7]));
  return StorageResultPassed;
}

/**
  Ask the transport for the data phase. StorageResultPassed: go ahead.
**/
STORAGE_RESULT
ScsiDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  )
{
  EFI_STATUS  Status;

  Status = TransportDataBegin (Dev, Command, DataIn, Total);
  if (Status == EFI_PROTOCOL_ERROR) {
    Command->PhaseError = TRUE;
    Command->Status     = SCSI_STATUS_CHECK;
    return StorageResultDone;
  }

  if (EFI_ERROR (Status)) {
    return StorageResultAbandoned;
  }

  Command->DataBegun = TRUE;
  return StorageResultPassed;
}

/**
  BlockIo read, timed for the statistics.
**/
STATIC
EFI_STATUS
MediumRead (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT64              Lba,
  IN UINTN               Length,
  IN VOID                *Buffer
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_STATUS             Status;
  UINT64                 Start;

  BlockIo          = Dev->BlockIo;
  Start            = GetPerformanceCounter ();
  Status           = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Lba, Length, Buffer);
  Dev->MediaTicks += GetPerformanceCounter () - Start;
  Dev->MediaCalls++;
  return Status;
}

/**
  Wait for the background read into Data[Index], if any (the time counts
  as medium time).
**/
STATIC
VOID
WindowWait (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Index
  )
{
  STORAGE_WINDOW  *Window;
  UINT64          Start;

  Window = &Dev->Window[Index];
  if (!Window->Pending) {
    return;
  }

  Start = GetPerformanceCounter ();
  while (gBS->CheckEvent (Dev->AheadToken.Event) != EFI_SUCCESS) {
  }

  Dev->MediaTicks += GetPerformanceCounter () - Start;
  Window->Pending  = FALSE;
  if (EFI_ERROR (Dev->AheadToken.TransactionStatus)) {
    Window->Valid = FALSE;
  }
}

VOID
PrefetchDrop (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  WindowWait (Dev, 0);
  WindowWait (Dev, 1);
  Dev->Window[0].Valid = FALSE;
  Dev->Window[1].Valid = FALSE;
}

BOOLEAN
PrefetchFind (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT64              Lba,
  IN  UINTN               Length,
  OUT UINTN               *Index,
  OUT UINTN               *Offset
  )
{
  STORAGE_WINDOW  *Window;
  UINT64          Skip;
  UINTN           Buffer;

  for (Buffer = 0; Buffer < 2; Buffer++) {
    Window = &Dev->Window[Buffer];
    if (!Window->Valid || (Lba < Window->Lba)) {
      continue;
    }

    Skip = MultU64x32 (Lba - Window->Lba, Dev->BlockIo->Media->BlockSize);
    if ((Skip < Window->Length) && (Length <= Window->Length - Skip)) {
      WindowWait (Dev, Buffer);
      if (!Window->Valid) {
        continue;                                // the read failed
      }

      *Index  = Buffer;
      *Offset = (UINTN)Skip;
      return TRUE;
    }
  }

  return FALSE;
}

/**
  @return The first block after what Data[Index] holds, MAX_UINT64 if it
          holds nothing.
**/
STATIC
UINT64
WindowEnd (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Index
  )
{
  STORAGE_WINDOW  *Window;

  Window = &Dev->Window[Index];
  return Window->Valid ? Window->Lba + Window->Length / Dev->BlockIo->Media->BlockSize : MAX_UINT64;
}

/**
  Read what follows a READ into the idle buffer while its last chunk goes
  to the host: a sequential host (dd, an image copy) finds its next READ
  ready. Twice as long as the READ (up to a buffer): hosts repeat their
  request size, so a buffer serves two READs of half its size and the
  medium sees fewer, longer requests. When the buffer in flight still
  holds the start of the next READ, what follows that is read. Writes drop
  it.

  @param[in] End    The first block after the READ.
  @param[in] Index  The buffer in flight.
**/
STATIC
VOID
ReadAhead (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT64              End,
  IN UINT64              Total,
  IN UINTN               Index
  )
{
  EFI_BLOCK_IO_MEDIA  *Media;
  STORAGE_WINDOW      *Window;
  UINT64              Lba;
  UINT64              Left;
  UINTN               Length;

  Media = Dev->BlockIo->Media;
  Lba   = End;
  if ((WindowEnd (Dev, Index) != MAX_UINT64) && (WindowEnd (Dev, Index) > End)) {
    Lba = WindowEnd (Dev, Index);
  }

  Window = &Dev->Window[Index ^ 1];
  if ((Lba > Media->LastBlock) || (Window->Valid && (Window->Lba == Lba))) {
    return;                                      // the end, or there already
  }

  WindowWait (Dev, 0);                           // one background read at a time
  WindowWait (Dev, 1);
  Window->Valid = FALSE;
  Left          = MultU64x32 (Media->LastBlock - Lba + 1, Media->BlockSize);
  Length        = (UINTN)MIN (MIN (Left, MultU64x32 (Total, 2)), (UINT64)Dev->DataSize);
  if (Dev->BlockIo2 != NULL) {
    //
    // In the background (BlockIo2): the read may outlast this transfer
    // and overlap the next READ's, which the buffer in flight may hold.
    //
    Dev->AheadToken.TransactionStatus = EFI_SUCCESS;
    gBS->CheckEvent (Dev->AheadToken.Event);     // clear a stale signal
    Dev->MediaCalls++;
    if (!EFI_ERROR (Dev->BlockIo2->ReadBlocksEx (Dev->BlockIo2, Media->MediaId, Lba, &Dev->AheadToken, Length, Dev->Data[Index ^ 1]))) {
      Window->Valid   = TRUE;
      Window->Pending = TRUE;
      Window->Lba     = Lba;
      Window->Length  = Length;
    }

    return;
  }

  if (!EFI_ERROR (MediumRead (Dev, Lba, Length, Dev->Data[Index ^ 1]))) {
    Window->Valid  = TRUE;
    Window->Lba    = Lba;
    Window->Length = Length;
  }
}

STATIC
STORAGE_RESULT
Read (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN UINT64              Lba,
  IN UINT64              Blocks
  )
{
  UINT32          ResetCount;
  UINTN           BlockSize;
  UINT64          Total;
  UINT64          Remaining;
  UINT64          Sent;
  UINTN           Length;
  UINTN           InFlight;
  UINTN           Current;
  UINTN           Offset;
  STORAGE_RESULT  Result;
  EFI_STATUS      ReadStatus;

  if (!MediumReady (Dev) || !InRange (Dev, Lba, Blocks)) {
    return StorageResultFailed;
  }

  BlockSize  = Dev->BlockIo->Media->BlockSize;
  Total      = MultU64x32 (Blocks, (UINT32)BlockSize);
  ResetCount = Dev->ResetCount;
  if (Total == 0) {
    return StorageResultPassed;
  }

  //
  // The first chunk is read before the data phase is announced, unless
  // the previous READ read it ahead; then chunk n + 1 is read from the
  // medium while chunk n goes to the host, and the chunk after the last
  // one is read ahead while the last one goes.
  //
  Length = (UINTN)MIN (Total, (UINT64)Dev->DataSize);
  if (PrefetchFind (Dev, Lba, Length, &Current, &Offset)) {
    ReadStatus = EFI_SUCCESS;
    Dev->PrefetchHits++;
  } else {
    PrefetchDrop (Dev);
    Current    = 0;
    Offset     = 0;
    ReadStatus = MediumRead (Dev, Lba, Length, Dev->Data[0]);
    if (!EFI_ERROR (ReadStatus)) {
      Dev->Window[0].Valid  = TRUE;
      Dev->Window[0].Lba    = Lba;
      Dev->Window[0].Length = Length;
    }
  }

  if (EFI_ERROR (ReadStatus)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: read at LBA 0x%lx: %r\n", Lba, ReadStatus));
    return Fail (Dev, EFI_SCSI_SK_MEDIUM_ERROR, SCSI_ASC_READ_ERROR);
  }

  Result = ScsiDataBegin (Dev, Command, TRUE, Total);
  if (Result != StorageResultPassed) {
    return Result;
  }

  Sent = 0;
  if (EFI_ERROR (StorageSubmit (Dev, PipeDataIn, Dev->Data[Current] + Offset, Length))) {
    return StorageResultAbandoned;
  }

  InFlight   = Length;
  Remaining  = Total - Length;
  Lba       += Length / BlockSize;
  while (Remaining != 0) {
    Length                         = (UINTN)MIN (Remaining, (UINT64)Dev->DataSize);
    WindowWait (Dev, Current ^ 1);
    Dev->Window[Current ^ 1].Valid = FALSE;
    ReadStatus                     = MediumRead (Dev, Lba, Length, Dev->Data[Current ^ 1]);
    if (!EFI_ERROR (ReadStatus)) {
      Dev->Window[Current ^ 1].Valid  = TRUE;
      Dev->Window[Current ^ 1].Lba    = Lba;
      Dev->Window[Current ^ 1].Length = Length;
    }

    if (EFI_ERROR (StorageWait (Dev, PipeDataIn, ResetCount, NULL))) {
      return StorageResultAbandoned;
    }

    Sent    += InFlight;
    InFlight = 0;
    if (EFI_ERROR (ReadStatus)) {
      break;
    }

    Current ^= 1;
    if (EFI_ERROR (StorageSubmit (Dev, PipeDataIn, Dev->Data[Current], Length))) {
      return StorageResultAbandoned;
    }

    InFlight   = Length;
    Remaining -= Length;
    Lba       += Length / BlockSize;
  }

  if (InFlight != 0) {
    ReadAhead (Dev, Lba, Total, Current);
    Dev->ReadyNext = (Dev->Window[0].Valid || Dev->Window[1].Valid) && (Dev->Transport == UsbStorageTransportUas);
    if (Dev->ReadyNext && Dev->Xfer[PipeCommand].Done) {
      Dev->ReadyNext = FALSE;
      UasReadyNext (Dev);
    }

    if (EFI_ERROR (StorageWait (Dev, PipeDataIn, ResetCount, NULL))) {
      Dev->ReadyNext     = FALSE;
      PrefetchDrop (Dev);
      return StorageResultAbandoned;
    }

    Dev->ReadyNext = FALSE;

    Sent += InFlight;
  }

  Dev->Status.BytesRead += Sent;
  Command->Transferred   = Sent;
  Command->Status        = SCSI_STATUS_GOOD;
  if (EFI_ERROR (ReadStatus)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: read at LBA 0x%lx: %r\n", Lba, ReadStatus));
    ScsiSetSense (Dev, EFI_SCSI_SK_MEDIUM_ERROR, SCSI_ASC_READ_ERROR, 0);
    Command->Status = SCSI_STATUS_CHECK;
  }

  return StorageResultDone;
}

STATIC
STORAGE_RESULT
Write (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN UINT64              Lba,
  IN UINT64              Blocks
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT32                 ResetCount;
  UINTN                  BlockSize;
  UINT64                 Total;
  UINT64                 Remaining;
  UINT64                 Received;
  UINTN                  Length;
  UINTN                  Expected;
  UINTN                  Bytes;
  UINTN                  Current;
  BOOLEAN                Outstanding;
  STORAGE_RESULT         Result;
  EFI_STATUS             WriteStatus;
  UINT64                 Start;

  if (!MediumReady (Dev)) {
    return StorageResultFailed;
  }

  if (Dev->ReadOnly) {
    return Fail (Dev, EFI_SCSI_SK_DATA_PROTECT, EFI_SCSI_ASC_WRITE_PROTECTED);
  }

  PrefetchDrop (Dev);
  if (!InRange (Dev, Lba, Blocks)) {
    return StorageResultFailed;
  }

  BlockIo    = Dev->BlockIo;
  BlockSize  = BlockIo->Media->BlockSize;
  Total      = MultU64x32 (Blocks, (UINT32)BlockSize);
  ResetCount = Dev->ResetCount;
  if (Total == 0) {
    return StorageResultPassed;
  }

  Result = ScsiDataBegin (Dev, Command, FALSE, Total);
  if (Result != StorageResultPassed) {
    return Result;
  }

  //
  // Chunk n + 1 comes from the host while chunk n goes to the medium.
  //
  Received    = 0;
  Current     = 0;
  WriteStatus = EFI_SUCCESS;
  Expected    = (UINTN)MIN (Total, (UINT64)Dev->DataSize);
  Remaining   = Total - Expected;
  if (EFI_ERROR (StorageSubmit (Dev, PipeDataOut, Dev->Data[0], Expected))) {
    return StorageResultAbandoned;
  }

  for ( ; ;) {
    if (EFI_ERROR (StorageWait (Dev, PipeDataOut, ResetCount, &Bytes))) {
      return StorageResultAbandoned;
    }

    Received += Bytes;
    if (Bytes != Expected) {
      //
      // Short packet: the host sent less than it announced. Write what
      // came in whole blocks and report the rest as residue.
      //
      Remaining = 0;
      Bytes    -= Bytes % BlockSize;
    }

    Outstanding = FALSE;
    Length      = 0;
    if (Remaining != 0) {
      Length = (UINTN)MIN (Remaining, (UINT64)Dev->DataSize);
      if (EFI_ERROR (StorageSubmit (Dev, PipeDataOut, Dev->Data[Current ^ 1], Length))) {
        return StorageResultAbandoned;
      }

      Outstanding = TRUE;
      Remaining  -= Length;
    }

    if (Bytes != 0) {
      Start            = GetPerformanceCounter ();
      WriteStatus      = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Lba, Bytes, Dev->Data[Current]);
      Dev->MediaTicks += GetPerformanceCounter () - Start;
      Dev->MediaCalls++;
      if (EFI_ERROR (WriteStatus)) {
        DEBUG ((DEBUG_ERROR, "UsbStorage: write at LBA 0x%lx: %r\n", Lba, WriteStatus));
        if (Outstanding) {
          StorageAbort (Dev, PipeDataOut);
        }

        break;
      }

      Dev->Status.BytesWritten += Bytes;
      Lba                      += Bytes / BlockSize;
    }

    if (!Outstanding) {
      break;
    }

    Current ^= 1;
    Expected = Length;
  }

  if (!EFI_ERROR (WriteStatus) && (Command->Cdb[0] != EFI_SCSI_OP_WRITE6) && ((Command->Cdb[1] & BIT3) != 0)) {
    WriteStatus = BlockIo->FlushBlocks (BlockIo);   // FUA
  }

  Command->Transferred = Received;
  Command->Status      = SCSI_STATUS_GOOD;
  if (EFI_ERROR (WriteStatus)) {
    ScsiSetSense (Dev, EFI_SCSI_SK_MEDIUM_ERROR, SCSI_ASC_WRITE_ERROR, 0);
    Command->Status = SCSI_STATUS_CHECK;
  } else if (Received != Total) {
    ScsiSetSense (Dev, EFI_SCSI_SK_ABORT, 0, 0);    // aborted command
    Command->PhaseError = TRUE;
    Command->Status     = SCSI_STATUS_CHECK;
  }

  return StorageResultDone;
}

STORAGE_RESULT
ScsiCommand (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_COMMAND     *Command,
  OUT UINTN               *DataLength
  )
{
  UINT8       *Cb;
  EFI_STATUS  Status;
  UINT8       Direction;
  UINT32      Length;

  Cb          = Command->Cdb;
  *DataLength = 0;
  if (Command->Lun >= Dev->LunCount) {
    //
    // No such LUN (UAS addresses any; BOT CBWs are checked).
    //
    switch (Cb[0]) {
      case EFI_SCSI_OP_INQUIRY:
        return Inquiry (Dev, Command, DataLength);
      case SCSI_OP_REPORT_LUNS:
        return ReportLuns (Dev, Cb, DataLength);
      case EFI_SCSI_OP_REQUEST_SENSE:
        ScsiSetSense (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LUN_NOT_SUPPORTED, 0);
        return RequestSense (Dev, Cb, DataLength);
      default:
        return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LUN_NOT_SUPPORTED);
    }
  }

  SelectLun (Dev, (UINTN)Command->Lun);
  if ((Cb[0] != EFI_SCSI_OP_REQUEST_SENSE) && (Cb[0] != EFI_SCSI_OP_INQUIRY)) {
    ScsiSetSense (Dev, EFI_SCSI_SK_NO_SENSE, 0, 0);
  }

  if ((Dev->BlockIo == NULL) || Dev->FullPassThru) {
    //
    // Whole device (PassThru.c): the device answers REQUEST SENSE (its
    // sense includes the unit's) and REPORT LUNS (its LUNs) itself; a
    // medium keeps READ / WRITE on BlockIo, and with them what must agree
    // with BlockIo (flush, eject: no unit power-down under BlockIo) and
    // the write protection the host is told about.
    //
    switch (Cb[0]) {
      case EFI_SCSI_OP_REQUEST_SENSE:
        return RequestSense (Dev, Cb, DataLength);

      case SCSI_OP_REPORT_LUNS:
        return ReportLuns (Dev, Cb, DataLength);

      case EFI_SCSI_OP_READ6:
      case EFI_SCSI_OP_READ10:
      case EFI_SCSI_OP_READ16:
      case EFI_SCSI_OP_WRITE6:
      case EFI_SCSI_OP_WRITE10:
      case EFI_SCSI_OP_WRITE16:
      case EFI_SCSI_OP_SYNC_CACHE:
      case SCSI_OP_SYNC_CACHE16:
      case EFI_SCSI_OP_START_STOP_UNIT:
        if (Dev->BlockIo != NULL) {
          break;                                 // below
        }

        //
        // Fall through: a pass-through only unit.
        //
      default:
        if ((Dev->BlockIo != NULL) && Dev->ReadOnly &&
            ((Cb[0] == EFI_SCSI_OP_MODE_SEN6) || (Cb[0] == EFI_SCSI_OP_MODE_SEN10)))
        {
          break;                                 // below: write protected
        }

        if (PassThruAccepts (Dev, Cb, &Direction, &Length)) {
          return PassThruCommand (Dev, Command, Direction, Length);
        }

        if (PassThruModifies (Cb) && Dev->ReadOnly) {
          return Fail (Dev, EFI_SCSI_SK_DATA_PROTECT, EFI_SCSI_ASC_WRITE_PROTECTED);
        }

        if (Dev->BlockIo == NULL) {
          DEBUG ((DEBUG_VERBOSE, "UsbStorage: SCSI opcode 0x%02x not passed through\n", Cb[0]));
          return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_CMD);
        }

        break;                                   // below: emulated
    }
  }

  switch (Cb[0]) {
    case EFI_SCSI_OP_TEST_UNIT_READY:
      return MediumReady (Dev) ? StorageResultPassed : StorageResultFailed;

    case EFI_SCSI_OP_REQUEST_SENSE:
      return RequestSense (Dev, Cb, DataLength);

    case EFI_SCSI_OP_INQUIRY:
      if (PassThruAccepts (Dev, Cb, &Direction, &Length)) {
        return PassThruCommand (Dev, Command, Direction, Length);
      }

      return Inquiry (Dev, Command, DataLength);

    case SCSI_OP_REPORT_LUNS:
      return ReportLuns (Dev, Cb, DataLength);

    case EFI_SCSI_OP_MODE_SEN6:
    case EFI_SCSI_OP_MODE_SEN10:
      return ModeSense (Dev, Cb, DataLength);

    case EFI_SCSI_OP_READ_CAPACITY:
    case EFI_SCSI_OP_READ_CAPACITY16:
      return ReadCapacity (Dev, Cb, DataLength);

    case SCSI_OP_READ_FORMAT_CAP:
      return ReadFormatCapacities (Dev, Cb, DataLength);

    case EFI_SCSI_OP_READ6:
      return Read (Dev, Command, BE32 (&Cb[0]) & 0x1FFFFF, (Cb[4] == 0) ? 256 : Cb[4]);

    case EFI_SCSI_OP_READ10:
      return Read (Dev, Command, BE32 (&Cb[2]), BE16 (&Cb[7]));

    case EFI_SCSI_OP_READ16:
      return Read (Dev, Command, BE64 (&Cb[2]), BE32 (&Cb[10]));

    case EFI_SCSI_OP_WRITE6:
      return Write (Dev, Command, BE32 (&Cb[0]) & 0x1FFFFF, (Cb[4] == 0) ? 256 : Cb[4]);

    case EFI_SCSI_OP_WRITE10:
      return Write (Dev, Command, BE32 (&Cb[2]), BE16 (&Cb[7]));

    case EFI_SCSI_OP_WRITE16:
      return Write (Dev, Command, BE64 (&Cb[2]), BE32 (&Cb[10]));

    case EFI_SCSI_OP_SYNC_CACHE:
    case SCSI_OP_SYNC_CACHE16:
      if (!MediumReady (Dev)) {
        return StorageResultFailed;
      }

      Status = Dev->ReadOnly ? EFI_SUCCESS : Dev->BlockIo->FlushBlocks (Dev->BlockIo);
      return EFI_ERROR (Status) ? Fail (Dev, EFI_SCSI_SK_MEDIUM_ERROR, SCSI_ASC_WRITE_ERROR) : StorageResultPassed;

    case EFI_SCSI_OP_VERIFY:
      return MediumReady (Dev) ? StorageResultPassed : StorageResultFailed;   // nothing to compare against

    case SCSI_OP_PREVENT_ALLOW:
      return StorageResultPassed;

    case EFI_SCSI_OP_START_STOP_UNIT:
      if ((Cb[4] & BIT1) != 0) {
        //
        // Load / eject: eject flushes and reports "no medium" from then on.
        //
        if ((Cb[4] & BIT0) == 0) {
          if (!Dev->ReadOnly) {
            Dev->BlockIo->FlushBlocks (Dev->BlockIo);
          }

          Dev->Luns[Dev->CurrentLun].Ejected = TRUE;
          Dev->Status.Ejected                = TRUE;
          DEBUG ((DEBUG_INFO, "UsbStorage: LUN %u ejected by the host\n", Dev->CurrentLun));
        } else {
          Dev->Luns[Dev->CurrentLun].Ejected = FALSE;
        }
      }

      return StorageResultPassed;

    default:
      if (PassThruAccepts (Dev, Cb, &Direction, &Length)) {
        return PassThruCommand (Dev, Command, Direction, Length);
      }

      DEBUG ((DEBUG_VERBOSE, "UsbStorage: SCSI opcode 0x%02x not supported\n", Cb[0]));
      return Fail (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_CMD);
  }
}
