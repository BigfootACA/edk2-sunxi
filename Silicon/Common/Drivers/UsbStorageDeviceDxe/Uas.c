/** @file
  USB storage device: USB Attached SCSI (alternate setting 1). Without
  streams the device sends READ / WRITE READY before each data phase; with
  streams (SuperSpeed) status and data go on the command's stream. One
  command runs at a time, so task management IUs find nothing to act on.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "UsbStorageDeviceDxe.h"

VOID
UasArm (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  STORAGE_XFER  *Rx;

  Rx = &Dev->Xfer[PipeCommand];
  if (Rx->Pending || (Rx->Done && Dev->CommandArmed)) {
    return;
  }

  Dev->CommandArmed = TRUE;
  StorageSubmit (Dev, PipeCommand, Dev->Command, STORAGE_COMMAND_BUFFER);
}

/**
  Wait for the status IU still going (streams, SendStatusIu), so that
  StatusIu can be written.
**/
STATIC
VOID
UasStatusIdle (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  if (Dev->Xfer[PipeStatus].Pending) {
    StorageWait (Dev, PipeStatus, Dev->ResetCount, NULL);
  }
}

/**
  Send IU (Length bytes, already in Dev->StatusIu) on the status pipe;
  with Last, the receive of the next IU is queued first.
**/
STATIC
EFI_STATUS
SendStatusIu (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Length,
  IN BOOLEAN             Last,
  IN UINT32              ResetCount
  )
{
  if (Last) {
    UasArm (Dev);
  }

  if (Last && (Dev->StreamCount != 0)) {
    //
    // Streams: the status goes on its own endpoint, the next command's
    // data need not wait for it (UasStatusIdle does, before StatusIu is
    // used again).
    //
    return StorageSubmit (Dev, PipeStatus, Dev->StatusIu, Length);
  }

  return StorageSend (Dev, PipeStatus, Dev->StatusIu, Length, ResetCount);
}

STATIC
VOID
SendSense (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT8               Status,
  IN UINT32              ResetCount
  )
{
  UAS_SENSE_IU  *Iu;
  UINTN         Length;

  UasStatusIdle (Dev);
  Iu = (UAS_SENSE_IU *)Dev->StatusIu;
  ZeroMem (Iu, sizeof (*Iu));
  Iu->IuId   = UAS_IU_SENSE;
  Iu->Tag    = Dev->UasTag;
  Iu->Status = Status;
  Length     = sizeof (*Iu);
  if (Status != SCSI_STATUS_GOOD) {
    ScsiGetSense (Dev, (UINT8 *)(Iu + 1));
    Iu->Length = SwapBytes16 (STORAGE_SENSE_LENGTH);
    Length    += STORAGE_SENSE_LENGTH;
    ScsiSetSense (Dev, EFI_SCSI_SK_NO_SENSE, 0, 0);
    Dev->Status.Errors++;
  }

  SendStatusIu (Dev, Length, TRUE, ResetCount);
}

STATIC
VOID
SendResponse (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT16              Tag,
  IN UINT8               ResponseCode,
  IN UINT32              ResetCount
  )
{
  UAS_RESPONSE_IU  *Iu;

  UasStatusIdle (Dev);
  Iu = (UAS_RESPONSE_IU *)Dev->StatusIu;
  ZeroMem (Iu, sizeof (*Iu));
  Iu->IuId         = UAS_IU_RESPONSE;
  Iu->Tag          = Tag;
  Iu->ResponseCode = ResponseCode;
  SendStatusIu (Dev, sizeof (*Iu), TRUE, ResetCount);
}

EFI_STATUS
UasDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  )
{
  UINT8  *Iu;

  if (Dev->StreamCount != 0) {
    return EFI_SUCCESS;                          // streams: the data goes on the tag's stream, no READY IU
  }

  if (Dev->EarlyReady && DataIn && (Dev->EarlyTag == Dev->UasTag) && (Dev->EarlyResetCount == Dev->ResetCount)) {
    Dev->EarlyReady = FALSE;
    return EFI_SUCCESS;                          // UasReadyNext announced it
  }

  Dev->EarlyReady = FALSE;
  Iu              = Dev->StatusIu;
  Iu[0]           = DataIn ? UAS_IU_READ_READY : UAS_IU_WRITE_READY;
  Iu[1] = 0;
  WriteUnaligned16 ((UINT16 *)&Iu[2], Dev->UasTag);
  return EFI_ERROR (SendStatusIu (Dev, 4, FALSE, Dev->ResetCount)) ? EFI_ABORTED : EFI_SUCCESS;
}

STATIC
UINT64
UasLun (
  IN USB_STORAGE_DEVICE  *Dev,
  IN CONST UINT8         *Lun
  );

VOID
UasReadyNext (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  STORAGE_XFER    *Rx;
  UAS_COMMAND_IU  *Iu;
  UINT8           *Cdb;
  UINT64          Lba;
  UINT64          Bytes;
  UINT8           *Ready;
  UINTN           Index;
  UINTN           Offset;

  //
  // Without streams (not offered) the host starts the data transfer of a
  // command only on its READ READY: sent while the current data goes,
  // the host queues the next data transfer behind the current one and
  // the pipe does not idle for a status / READ READY round trip. Only for
  // a READ whose first chunk is read ahead, which then cannot fail before
  // its data phase.
  //
  Rx = &Dev->Xfer[PipeCommand];
  Iu = (UAS_COMMAND_IU *)Dev->Command;
  if ((Dev->Transport != UsbStorageTransportUas) || (Dev->StreamCount != 0) || !Rx->Done || !Dev->CommandArmed ||
      (Rx->Status != UsbTransferStatusComplete) || (Rx->Bytes < sizeof (*Iu)) ||
      (Iu->IuId != UAS_IU_COMMAND) || (UasLun (Dev, Iu->Lun) != Dev->CurrentLun) || (Dev->BlockIo == NULL) ||
      Dev->Luns[Dev->CurrentLun].Ejected)
  {
    return;
  }

  Cdb = Iu->Cdb;
  if (Cdb[0] == EFI_SCSI_OP_READ10) {
    Lba   = SwapBytes32 (ReadUnaligned32 ((UINT32 *)&Cdb[2]));
    Bytes = SwapBytes16 (ReadUnaligned16 ((UINT16 *)&Cdb[7]));
  } else if (Cdb[0] == EFI_SCSI_OP_READ16) {
    Lba   = SwapBytes64 (ReadUnaligned64 ((UINT64 *)&Cdb[2]));
    Bytes = SwapBytes32 (ReadUnaligned32 ((UINT32 *)&Cdb[10]));
  } else {
    return;
  }

  Bytes = MultU64x32 (Bytes, Dev->BlockIo->Media->BlockSize);
  if ((Bytes == 0) || !PrefetchFind (Dev, Lba, (UINTN)MIN (Bytes, (UINT64)Dev->DataSize), &Index, &Offset)) {
    return;
  }

  Ready    = Dev->StatusIu;
  Ready[0] = UAS_IU_READ_READY;
  Ready[1] = 0;
  WriteUnaligned16 ((UINT16 *)&Ready[2], Iu->Tag);
  if (!EFI_ERROR (StorageSend (Dev, PipeStatus, Ready, 4, Dev->ResetCount))) {
    Dev->EarlyReady      = TRUE;
    Dev->EarlyTag        = Iu->Tag;
    Dev->EarlyResetCount = Dev->ResetCount;
  }
}

/**
  @return Index in Dev->Luns of an 8-byte SAM LUN (peripheral device
          addressing, as REPORT LUNS lists them), MAX_UINT64 if none.
**/
STATIC
UINT64
UasLun (
  IN USB_STORAGE_DEVICE  *Dev,
  IN CONST UINT8         *Lun
  )
{
  UINTN  Index;

  if (Lun[0] != 0) {
    return MAX_UINT64;
  }

  for (Index = 2; Index < 8; Index++) {
    if (Lun[Index] != 0) {
      return MAX_UINT64;
    }
  }

  return (Lun[1] < Dev->LunCount) ? Lun[1] : MAX_UINT64;
}

STATIC
VOID
TaskManagement (
  IN USB_STORAGE_DEVICE      *Dev,
  IN UAS_TASK_MANAGEMENT_IU  *Iu,
  IN UINT32                  ResetCount
  )
{
  UINT8   Code;
  UINT64  Lun;
  UINTN   Index;

  DEBUG ((DEBUG_INFO, "UsbStorage: UAS task management function 0x%02x\n", Iu->Function));
  Lun = UasLun (Dev, Iu->Lun);
  if ((Lun == MAX_UINT64) && (Iu->Function != UAS_TMF_IT_NEXUS_RESET)) {
    Code = UAS_RC_INCORRECT_LUN;
  } else {
    switch (Iu->Function) {
      case UAS_TMF_ABORT_TASK:
      case UAS_TMF_ABORT_TASK_SET:
      case UAS_TMF_CLEAR_TASK_SET:
      case UAS_TMF_QUERY_TASK:
      case UAS_TMF_QUERY_TASK_SET:
      case UAS_TMF_QUERY_ASYNC:
        Code = UAS_RC_TMF_COMPLETE;              // no task in progress, no event pending
        break;

      case UAS_TMF_LU_RESET:
      case UAS_TMF_IT_NEXUS_RESET:
        ScsiSetSense (Dev, EFI_SCSI_SK_NO_SENSE, 0, 0);
        for (Index = 0; Index < Dev->LunCount; Index++) {
          if (((Lun == MAX_UINT64) || (Lun == Index)) && (Dev->Luns[Index].BlockIo != NULL) && !Dev->Luns[Index].ReadOnly) {
            Dev->Luns[Index].BlockIo->FlushBlocks (Dev->Luns[Index].BlockIo);
          }
        }

        Code = UAS_RC_TMF_COMPLETE;
        break;

      default:
        Code = UAS_RC_TMF_NOT_SUPPORTED;
        break;
    }
  }

  SendResponse (Dev, Iu->Tag, Code, ResetCount);
}

VOID
UasCommand (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Bytes
  )
{
  UAS_COMMAND_IU          Iu;
  UAS_TASK_MANAGEMENT_IU  Tm;
  STORAGE_COMMAND         Command;
  UINT32                  ResetCount;
  STORAGE_RESULT          Result;
  UINTN                   DataLength;

  ResetCount = Dev->ResetCount;
  if (Bytes < 4) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: UAS IU of %u bytes\n", Bytes));
    Dev->Status.Errors++;
    return;                                      // no tag to answer to
  }

  Dev->UasTag = ReadUnaligned16 ((UINT16 *)&Dev->Command[2]);
  if ((Dev->StreamCount != 0) && ((SwapBytes16 (Dev->UasTag) == 0) || (SwapBytes16 (Dev->UasTag) > Dev->StreamCount))) {
    DEBUG ((DEBUG_ERROR, "UsbStorage: UAS tag %u: no such stream\n", SwapBytes16 (Dev->UasTag)));
    Dev->Status.Errors++;
    UasArm (Dev);
    return;                                      // no stream to answer on
  }

  switch (Dev->Command[0]) {
    case UAS_IU_COMMAND:
      if (Bytes < sizeof (Iu)) {
        break;
      }

      CopyMem (&Iu, Dev->Command, sizeof (Iu));
      //
      // The host queues commands: receive the next IU while this one
      // runs, so it is there when this one's status has gone.
      //
      UasArm (Dev);
      Dev->Status.Transport = UsbStorageTransportUas;
      Dev->Status.Commands++;
      ZeroMem (&Command, sizeof (Command));
      CopyMem (Command.Cdb, Iu.Cdb, sizeof (Command.Cdb));   // additional CDB bytes: not used
      Command.Lun = UasLun (Dev, Iu.Lun);
      DataLength  = 0;
      Result      = ScsiCommand (Dev, &Command, &DataLength);
      if ((Result == StorageResultAbandoned) || (Dev->ResetCount != ResetCount)) {
        return;
      }

      switch (Result) {
        case StorageResultPassed:
          if (DataLength != 0) {
            if (EFI_ERROR (UasDataBegin (Dev, &Command, TRUE, DataLength)) ||
                EFI_ERROR (StorageSend (Dev, PipeDataIn, Dev->Small, DataLength, ResetCount)))
            {
              return;
            }
          }

          SendSense (Dev, SCSI_STATUS_GOOD, ResetCount);
          break;

        case StorageResultFailed:
          SendSense (Dev, SCSI_STATUS_CHECK, ResetCount);
          break;

        default:
          SendSense (Dev, (Command.PhaseError || (Command.Status != SCSI_STATUS_GOOD)) ? SCSI_STATUS_CHECK : SCSI_STATUS_GOOD, ResetCount);
          break;
      }

      return;

    case UAS_IU_TASK_MANAGEMENT:
      if (Bytes < sizeof (Tm)) {
        break;
      }

      CopyMem (&Tm, Dev->Command, sizeof (Tm));
      TaskManagement (Dev, &Tm, ResetCount);
      return;

    default:
      break;
  }

  DEBUG ((DEBUG_ERROR, "UsbStorage: invalid UAS IU 0x%02x (%u bytes)\n", Dev->Command[0], Bytes));
  Dev->Status.Errors++;
  SendResponse (Dev, Dev->UasTag, UAS_RC_INVALID_IU, ResetCount);
}
