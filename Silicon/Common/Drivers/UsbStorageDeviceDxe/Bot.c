/** @file
  USB storage device: Bulk-Only Transport (alternate setting 0), with the
  BOT 1.0 stall, residue and phase-error rules. The CSW is queued right
  after the data and the next CBW before the CSW goes out.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "UsbStorageDeviceDxe.h"

VOID
BotArm (
  IN USB_STORAGE_DEVICE  *Dev
  )
{
  STORAGE_XFER  *Rx;

  Rx = &Dev->Xfer[PipeDataOut];
  if (Dev->ResetRecovery || Rx->Pending || (Rx->Done && Dev->CommandArmed)) {
    return;                                      // stalled, or a CBW is there already
  }

  Dev->CommandArmed = TRUE;
  StorageSubmit (Dev, PipeDataOut, Dev->Command, STORAGE_COMMAND_BUFFER);
}

STATIC
VOID
SendCsw (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT8               Status,
  IN UINT32              Residue,
  IN UINT32              ResetCount
  )
{
  BOT_CSW  *Csw;

  Csw              = (BOT_CSW *)Dev->StatusIu;
  Csw->Signature   = BOT_CSW_SIGNATURE;
  Csw->Tag         = Dev->Cbw.Tag;
  Csw->DataResidue = Residue;
  Csw->Status      = Status;
  if (Status != BOT_CSW_PASSED) {
    Dev->Status.Errors++;
  }

  BotArm (Dev);
  StorageSend (Dev, PipeDataIn, Csw, BOT_CSW_LENGTH, ResetCount);
}

EFI_STATUS
BotDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  )
{
  UINT32   Hi;
  BOOLEAN  HostIn;

  //
  // BOT 6.7 cases 2/3, 7/13, 8/10: no data moved, phase error.
  //
  Hi     = Dev->Cbw.DataTransferLength;
  HostIn = (Dev->Cbw.Flags & BOT_CBW_FLAG_IN) != 0;
  if ((Hi != 0) && (HostIn == DataIn) && (Hi >= Total)) {
    return EFI_SUCCESS;
  }

  if (Hi != 0) {
    StorageStall (Dev, HostIn ? PipeDataIn : PipeDataOut);
  }

  return EFI_PROTOCOL_ERROR;
}

/**
  BOT data phase of a command that has no data or a small response
  (BOT 6.7: cases 1, 2, 4, 5, 6, 9, 10; case 7 is cut to the host's
  length, as SPC allocation lengths do).
**/
STATIC
VOID
SmallDataPhase (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_RESULT      Result,
  IN UINTN               DataLength,
  IN UINT32              ResetCount
  )
{
  UINT32   Hi;
  BOOLEAN  HostIn;
  UINT8    Status;
  UINT32   Residue;
  UINTN    Length;

  Hi      = Dev->Cbw.DataTransferLength;
  HostIn  = (Dev->Cbw.Flags & BOT_CBW_FLAG_IN) != 0;
  Status  = (Result == StorageResultPassed) ? BOT_CSW_PASSED : BOT_CSW_FAILED;
  Residue = Hi;
  if (Result != StorageResultPassed) {
    DataLength = 0;
  }

  if (DataLength == 0) {
    if (Hi != 0) {
      StorageStall (Dev, HostIn ? PipeDataIn : PipeDataOut);
    }
  } else if (Hi == 0) {
    Status  = BOT_CSW_PHASE_ERROR;               // case 2
    Residue = 0;
  } else if (!HostIn) {
    StorageStall (Dev, PipeDataOut);             // case 10
    Status = BOT_CSW_PHASE_ERROR;
  } else {
    Length = MIN (DataLength, Hi);
    if (EFI_ERROR (StorageSend (Dev, PipeDataIn, Dev->Small, Length, ResetCount))) {
      return;
    }

    Residue = Hi - (UINT32)Length;
    if (Residue != 0) {
      StorageStall (Dev, PipeDataIn);            // case 5
    }
  }

  SendCsw (Dev, Status, Residue, ResetCount);
}

VOID
BotCommand (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Bytes
  )
{
  BOT_CBW          *Cbw;
  STORAGE_COMMAND  Command;
  UINT32           ResetCount;
  STORAGE_RESULT   Result;
  UINTN            DataLength;
  UINT32           Residue;
  UINT8            Status;

  ResetCount = Dev->ResetCount;
  Cbw        = &Dev->Cbw;
  CopyMem (Cbw, Dev->Command, sizeof (*Cbw));
  if ((Bytes != BOT_CBW_LENGTH) || (Cbw->Signature != BOT_CBW_SIGNATURE) || (Cbw->Lun >= Dev->LunCount) ||
      (Cbw->CbLength == 0) || (Cbw->CbLength > sizeof (Cbw->Cb)))
  {
    //
    // Not valid / not meaningful (BOT 6.2): stall both pipes until the
    // host recovers with a reset.
    //
    DEBUG ((DEBUG_ERROR, "UsbStorage: bad CBW (%u bytes, signature 0x%08x, LUN %u)\n", Bytes, Cbw->Signature, Cbw->Lun));
    StorageStall (Dev, PipeDataIn);
    StorageStall (Dev, PipeDataOut);
    Dev->ResetRecovery = TRUE;
    Dev->Status.Errors++;
    return;
  }

  Dev->Status.Transport = UsbStorageTransportBot;
  Dev->Status.Commands++;
  ZeroMem (&Command, sizeof (Command));
  CopyMem (Command.Cdb, Cbw->Cb, Cbw->CbLength);
  Command.Lun = Cbw->Lun;
  DataLength  = 0;
  Result     = ScsiCommand (Dev, &Command, &DataLength);
  if ((Result == StorageResultAbandoned) || (Dev->ResetCount != ResetCount)) {
    return;
  }

  if (Result != StorageResultDone) {
    SmallDataPhase (Dev, Result, DataLength, ResetCount);
    return;
  }

  //
  // READ / WRITE: data phase done (or refused, then stalled already).
  //
  Residue = Cbw->DataTransferLength - (UINT32)Command.Transferred;
  if (Command.PhaseError) {
    Status = BOT_CSW_PHASE_ERROR;
  } else {
    Status = (Command.Status == SCSI_STATUS_GOOD) ? BOT_CSW_PASSED : BOT_CSW_FAILED;
  }

  if (Command.DataBegun && (Residue != 0)) {
    StorageStall (Dev, ((Cbw->Flags & BOT_CBW_FLAG_IN) != 0) ? PipeDataIn : PipeDataOut);
  }

  SendCsw (Dev, Status, Residue, ResetCount);
}
