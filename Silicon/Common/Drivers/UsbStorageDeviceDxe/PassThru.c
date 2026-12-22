/** @file
  SCSI pass-through to the unit behind a LUN (UFS). READ / WRITE and the
  commands whose answers must agree with BlockIo stay emulated; in
  whole-device mode nearly everything passes. A command passes only if
  this table knows where its CDB gives length and direction (a UAS command
  IU has neither), and a command that changes the unit only on a writable
  LUN.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "UsbStorageDeviceDxe.h"

#define PASS_THRU_TIMEOUT  300000000                 // 100 ns units: 30 s

typedef enum {
  PtNoData,
  PtIn,
  PtOut
} PT_DIRECTION;

typedef struct {
  UINT8      OpCode;
  UINT8      Direction;                // PT_DIRECTION
  UINT8      LengthOffset;             // CDB byte of the big endian length
  UINT8      LengthBytes;              // 0: Fixed bytes
  BOOLEAN    Modifies;                 // changes the unit: writable LUNs only
  BOOLEAN    Blocks;                   // the length counts logical blocks
  UINT8      Fixed;
} PT_OPCODE;

STATIC CONST PT_OPCODE  mPassThruOpCodes[] = {
  { 0x00, PtNoData, 0,  0, FALSE, FALSE, 0 },   // TEST UNIT READY
  { 0x12, PtIn,     3,  2, FALSE, FALSE, 0 },   // INQUIRY
  { 0x1A, PtIn,     4,  1, FALSE, FALSE, 0 },   // MODE SENSE (6)
  { 0x1C, PtIn,     3,  2, FALSE, FALSE, 0 },   // RECEIVE DIAGNOSTIC RESULTS
  { 0x1E, PtNoData, 0,  0, FALSE, FALSE, 0 },   // PREVENT ALLOW MEDIUM REMOVAL
  { 0x25, PtIn,     0,  0, FALSE, FALSE, 8 },   // READ CAPACITY (10)
  { 0x2F, PtNoData, 0,  0, FALSE, FALSE, 0 },   // VERIFY (10), BYTCHK 0
  { 0x35, PtNoData, 0,  0, FALSE, FALSE, 0 },   // SYNCHRONIZE CACHE (10)
  { 0x37, PtIn,     7,  2, FALSE, FALSE, 0 },   // READ DEFECT DATA (10)
  { 0x3C, PtIn,     6,  3, FALSE, FALSE, 0 },   // READ BUFFER
  { 0x4D, PtIn,     7,  2, FALSE, FALSE, 0 },   // LOG SENSE
  { 0x5A, PtIn,     7,  2, FALSE, FALSE, 0 },   // MODE SENSE (10)
  { 0x91, PtNoData, 0,  0, FALSE, FALSE, 0 },   // SYNCHRONIZE CACHE (16)
  { 0x9E, PtIn,     10, 4, FALSE, FALSE, 0 },   // SERVICE ACTION IN (16): READ CAPACITY (16), ...
  { 0xA2, PtIn,     6,  4, FALSE, FALSE, 0 },   // SECURITY PROTOCOL IN (UFS RPMB)
  { 0xA3, PtIn,     6,  4, FALSE, FALSE, 0 },   // MAINTENANCE IN (REPORT SUPPORTED OPERATION CODES, ...)
  { 0xB7, PtIn,     6,  4, FALSE, FALSE, 0 },   // READ DEFECT DATA (12)
  { 0x08, PtIn,     4,  1, FALSE, TRUE,  0 },   // READ (6)
  { 0x28, PtIn,     7,  2, FALSE, TRUE,  0 },   // READ (10)
  { 0xA8, PtIn,     6,  4, FALSE, TRUE,  0 },   // READ (12)
  { 0x88, PtIn,     10, 4, FALSE, TRUE,  0 },   // READ (16)
  { 0x0A, PtOut,    4,  1, TRUE,  TRUE,  0 },   // WRITE (6)
  { 0x2A, PtOut,    7,  2, TRUE,  TRUE,  0 },   // WRITE (10)
  { 0xAA, PtOut,    6,  4, TRUE,  TRUE,  0 },   // WRITE (12)
  { 0x8A, PtOut,    10, 4, TRUE,  TRUE,  0 },   // WRITE (16)
  { 0x15, PtOut,    4,  1, TRUE,  FALSE, 0 },   // MODE SELECT (6)
  { 0x1B, PtNoData, 0,  0, TRUE,  FALSE, 0 },   // START STOP UNIT (UFS Device: power mode)
  { 0x1D, PtOut,    3,  2, TRUE,  FALSE, 0 },   // SEND DIAGNOSTIC
  { 0x3B, PtOut,    6,  3, TRUE,  FALSE, 0 },   // WRITE BUFFER
  { 0x42, PtOut,    7,  2, TRUE,  FALSE, 0 },   // UNMAP
  { 0x55, PtOut,    7,  2, TRUE,  FALSE, 0 },   // MODE SELECT (10)
  { 0xB5, PtOut,    6,  4, TRUE,  FALSE, 0 }    // SECURITY PROTOCOL OUT (UFS RPMB)
};

STATIC
CONST PT_OPCODE *
FindOpCode (
  IN UINT8  OpCode
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mPassThruOpCodes); Index++) {
    if (mPassThruOpCodes[Index].OpCode == OpCode) {
      return &mPassThruOpCodes[Index];
    }
  }

  return NULL;
}

VOID
PassThruOpen (
  IN STORAGE_LUN  *Lun
  )
{
  EFI_DEVICE_PATH_PROTOCOL         *DevicePath;
  EFI_DEVICE_PATH_PROTOCOL         *Remaining;
  EFI_EXT_SCSI_PASS_THRU_PROTOCOL  *PassThru;
  EFI_HANDLE                       Controller;
  UINT8                            *Target;
  EFI_STATUS                       Status;

  Lun->PassThru = NULL;
  Status        = gBS->HandleProtocol (Lun->MediaHandle, &gEfiDevicePathProtocolGuid, (VOID **)&DevicePath);
  if (EFI_ERROR (Status)) {
    return;
  }

  Remaining = DevicePath;
  Status    = gBS->LocateDevicePath (&gEfiExtScsiPassThruProtocolGuid, &Remaining, &Controller);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (Controller, &gEfiExtScsiPassThruProtocolGuid, (VOID **)&PassThru);
  }

  if (!EFI_ERROR (Status)) {
    Target = Lun->PassThruTarget;
    Status = PassThru->GetTargetLun (PassThru, Remaining, &Target, &Lun->PassThruLun);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "UsbStorage: medium is not a SCSI unit, no pass-through\n"));
    return;
  }

  Lun->PassThru = PassThru;
  DEBUG ((DEBUG_INFO, "UsbStorage: SCSI pass-through to LUN 0x%lx\n", Lun->PassThruLun));
}

STATIC
UINT8
CdbLength (
  IN UINT8  OpCode
  )
{
  switch (OpCode >> 5) {
    case 0:
      return 6;
    case 1:
    case 2:
      return 10;
    case 4:
      return 16;
    case 5:
      return 12;
    default:
      return 0;                        // variable length / reserved / vendor groups
  }
}

/**
  How Cdb would be passed through: direction and data length.

  @retval TRUE   Pass it through.
  @retval FALSE  Not passed through (emulate or reject it).
**/
BOOLEAN
PassThruAccepts (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  CONST UINT8         *Cdb,
  OUT UINT8               *Direction,
  OUT UINT32              *Length
  )
{
  CONST PT_OPCODE  *Op;
  UINTN            Byte;
  UINT32           BlockSize;

  if ((Dev->PassThru == NULL) || (CdbLength (Cdb[0]) == 0)) {
    return FALSE;
  }

  Op = FindOpCode (Cdb[0]);
  if (Op != NULL) {
    if (Op->Modifies && Dev->ReadOnly) {
      return FALSE;
    }

    *Direction = Op->Direction;
    *Length    = Op->Fixed;
    if (Op->LengthBytes != 0) {
      *Length = 0;
      for (Byte = 0; Byte < Op->LengthBytes; Byte++) {
        *Length = (*Length << 8) | Cdb[Op->LengthOffset + Byte];
      }
    }

    if (Op->Blocks) {
      if ((Cdb[0] == EFI_SCSI_OP_READ6) || (Cdb[0] == EFI_SCSI_OP_WRITE6)) {
        *Length = (*Length == 0) ? 256 : *Length;
      }

      BlockSize = (Dev->BlockIo != NULL) ? Dev->BlockIo->Media->BlockSize : Dev->UnitBlockSize;
      if ((BlockSize == 0) || (*Length > MAX_UINT32 / BlockSize)) {
        return FALSE;                  // no capacity: the unit cannot be read or written
      }

      *Length *= BlockSize;
    }

    if (*Length == 0) {
      *Direction = PtNoData;
    }

    return TRUE;
  }

  if (Dev->ReadOnly || (Dev->Transport != UsbStorageTransportBot)) {
    return FALSE;
  }

  *Length    = Dev->Cbw.DataTransferLength;
  *Direction = (*Length == 0) ? PtNoData : (((Dev->Cbw.Flags & BOT_CBW_FLAG_IN) != 0) ? PtIn : PtOut);
  return TRUE;
}

/**
  @retval TRUE  Cdb is a command known to change the unit.
**/
BOOLEAN
PassThruModifies (
  IN CONST UINT8  *Cdb
  )
{
  CONST PT_OPCODE  *Op;

  Op = FindOpCode (Cdb[0]);
  return (Op != NULL) && Op->Modifies;
}

/**
  Sense of a CHECK CONDITION into the device's sense (fixed or descriptor
  format).
**/
STATIC
VOID
TakeSense (
  IN USB_STORAGE_DEVICE  *Dev,
  IN CONST UINT8         *Sense,
  IN UINTN               Length
  )
{
  UINT8  Format;

  Format = Sense[0] & 0x7F;
  if (((Format == 0x70) || (Format == 0x71)) && (Length >= 14)) {
    ScsiSetSense (Dev, Sense[2] & 0x0F, Sense[12], Sense[13]);
  } else if (((Format == 0x72) || (Format == 0x73)) && (Length >= 4)) {
    ScsiSetSense (Dev, Sense[1] & 0x0F, Sense[2], Sense[3]);
  } else {
    ScsiSetSense (Dev, EFI_SCSI_SK_ABORT, 0, 0);
  }
}

/**
  Run Command on the unit, with its data phase.
**/
STORAGE_RESULT
PassThruCommand (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN UINT8               Direction,
  IN UINT32              Length
  )
{
  EFI_EXT_SCSI_PASS_THRU_SCSI_REQUEST_PACKET  Packet;
  UINT8                                       *Buffer;
  UINT8                                       *Sense;
  UINT32                                      ResetCount;
  UINTN                                       Bytes;
  STORAGE_RESULT                              Result;
  EFI_STATUS                                  Status;

  if (Length > Dev->DataSize) {
    ScsiSetSense (Dev, EFI_SCSI_SK_ILLEGAL_REQUEST, EFI_SCSI_ASC_INVALID_FIELD, 0);
    return StorageResultFailed;
  }

  //
  // A data buffer (the read-ahead is dropped); the small response
  // buffer takes the sense (both are DMA capable, page aligned).
  //
  ResetCount = Dev->ResetCount;
  PrefetchDrop (Dev);
  Buffer = Dev->Data[0];
  Sense      = Dev->Small;
  if (Direction == PtOut) {
    Result = ScsiDataBegin (Dev, Command, FALSE, Length);
    if (Result != StorageResultPassed) {
      return Result;
    }

    if (EFI_ERROR (StorageSubmit (Dev, PipeDataOut, Buffer, Length)) ||
        EFI_ERROR (StorageWait (Dev, PipeDataOut, ResetCount, &Bytes)))
    {
      return StorageResultAbandoned;
    }

    Command->Transferred = Bytes;
    Length               = (UINT32)Bytes;
    PrefetchDrop (Dev);                // the unit may change under it
  }

  ZeroMem (&Packet, sizeof (Packet));
  Packet.Timeout         = PASS_THRU_TIMEOUT;
  Packet.Cdb             = Command->Cdb;
  Packet.CdbLength       = CdbLength (Command->Cdb[0]);
  Packet.SenseData       = Sense;
  Packet.SenseDataLength = (UINT8)MIN (STORAGE_SMALL_BUFFER, 252);
  if (Direction == PtIn) {
    Packet.InDataBuffer     = Buffer;
    Packet.InTransferLength = Length;
    Packet.DataDirection    = EFI_EXT_SCSI_DATA_DIRECTION_READ;
  } else {
    Packet.OutDataBuffer     = Buffer;
    Packet.OutTransferLength = (Direction == PtOut) ? Length : 0;
    Packet.DataDirection     = EFI_EXT_SCSI_DATA_DIRECTION_WRITE;
  }

  Status = Dev->PassThru->PassThru (Dev->PassThru, Dev->PassThruTarget, Dev->PassThruLun, &Packet, NULL);
  if (EFI_ERROR (Status) && (Status != EFI_BAD_BUFFER_SIZE) &&
      (Packet.TargetStatus == EFI_EXT_SCSI_STATUS_TARGET_CHECK_CONDITION) && (Packet.SenseDataLength != 0))
  {
    //
    // UfsPassThru fails a CHECK CONDITION the unit answered with a
    // transfer error (OCS) too; its sense is there, the lengths are not
    // adjusted: no data.
    //
    Status                  = EFI_SUCCESS;
    Packet.InTransferLength = 0;
  }

  if (EFI_ERROR (Status) && (Status != EFI_BAD_BUFFER_SIZE)) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: pass-through of opcode 0x%02x: %r\n", Command->Cdb[0], Status));
    ScsiSetSense (Dev, EFI_SCSI_SK_HARDWARE_ERROR, 0x44, 0);      // internal target failure
    if (!Command->DataBegun) {
      return StorageResultFailed;
    }

    Command->Status = SCSI_STATUS_CHECK;
    return StorageResultDone;
  }

  if (Packet.TargetStatus == EFI_EXT_SCSI_STATUS_TARGET_CHECK_CONDITION) {
    TakeSense (Dev, Sense, Packet.SenseDataLength);
  }

  Command->Status = (Packet.TargetStatus == EFI_EXT_SCSI_STATUS_TARGET_GOOD) ? SCSI_STATUS_GOOD : SCSI_STATUS_CHECK;
  if ((Direction == PtIn) && (Packet.InTransferLength != 0)) {
    Result = ScsiDataBegin (Dev, Command, TRUE, Packet.InTransferLength);
    if (Result != StorageResultPassed) {
      return Result;
    }

    if (EFI_ERROR (StorageSend (Dev, PipeDataIn, Buffer, Packet.InTransferLength, ResetCount))) {
      return StorageResultAbandoned;
    }

    Command->Transferred = Packet.InTransferLength;
  } else if (!Command->DataBegun && (Command->Status != SCSI_STATUS_GOOD)) {
    return StorageResultFailed;        // sense set, no data
  }

  return StorageResultDone;
}

UINT32
PassThruBlockSize (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_LUN         *Lun
  )
{
  EFI_EXT_SCSI_PASS_THRU_SCSI_REQUEST_PACKET  Packet;
  UINT8                                       Cdb[10];
  UINT8                                       *Data;
  EFI_STATUS                                  Status;

  ZeroMem (Cdb, sizeof (Cdb));
  Cdb[0] = 0x25;                       // READ CAPACITY (10)
  Data   = Dev->Small;                 // DMA capable; the sense behind the data
  ZeroMem (Data, 8);
  ZeroMem (&Packet, sizeof (Packet));
  Packet.Timeout          = PASS_THRU_TIMEOUT;
  Packet.Cdb              = Cdb;
  Packet.CdbLength        = sizeof (Cdb);
  Packet.InDataBuffer     = Data;
  Packet.InTransferLength = 8;
  Packet.SenseData        = Data + 64;
  Packet.SenseDataLength  = 252;
  Packet.DataDirection    = EFI_EXT_SCSI_DATA_DIRECTION_READ;
  Status                  = Lun->PassThru->PassThru (Lun->PassThru, Lun->PassThruTarget, Lun->PassThruLun, &Packet, NULL);
  if (EFI_ERROR (Status) || (Packet.TargetStatus != EFI_EXT_SCSI_STATUS_TARGET_GOOD) || (Packet.InTransferLength < 8)) {
    return 0;
  }

  return SwapBytes32 (ReadUnaligned32 ((UINT32 *)&Data[4]));
}
