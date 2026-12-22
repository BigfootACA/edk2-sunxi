/** @file
  UEFI side of the fTPM NV persistence: a supplicant for OP-TEE's
  REE FS that keeps the TPM NV in a raw area of the boot medium, shared with
  the Windows and Linux supplicants (same OpteeRawFs on-disk format).

  OpteeSuppStart mounts the raw area and opens a session to the fTPM TA. It
  has to run before the first TPM command: the TA loads its NV when it is
  created, through REE FS RPCs only this session can serve (the CRB SMC path
  Tcg2Dxe uses cannot do RPC, and OP-TEE built with CFG_FTPM_CRB_NV_DEFERRED
  refuses CRB commands until the TA exists). CRB commands then only mark NV
  dirty; OpteeSuppFlush writes it back (TA_FTPM_NV_FLUSH). At ReadyToBoot
  the library flushes, at ExitBootServices it closes the session (an SMC,
  no block I/O); the TA stays alive (INSTANCE_KEEP_ALIVE) for the OS
  supplicant.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef OPTEE_SUPPLICANT_LIB_H_
#define OPTEE_SUPPLICANT_LIB_H_

#include <Uefi.h>
#include <Protocol/BlockIo.h>

/**
  Mount the REE FS raw area and open the fTPM TA session.

  @param[in] BlockIo  Media holding the area (the whole device, not a partition).
  @param[in] Offset   Byte offset of the area; a multiple of 4096 and of the block size.
  @param[in] Size     Byte size of the area; a multiple of 4096, 8 KiB .. 2 MiB.

  An area whose two table blocks are blank (all 0x00 or all 0xFF) is
  formatted; any other content without a valid table is left alone and the
  call fails, so a wrong offset cannot overwrite data.

  @retval EFI_SUCCESS          Session open; the TA has loaded (or created) its NV.
  @retval EFI_ALREADY_STARTED  Started before.
  @retval EFI_NOT_FOUND        No OP-TEE, no shared memory, or no fTPM TA.
  @retval EFI_VOLUME_CORRUPTED The area holds something that is not an OpteeRawFs.
  @retval other                Block I/O or OP-TEE error.
**/
EFI_STATUS
EFIAPI
OpteeSuppStart (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN UINT64                 Offset,
  IN UINT64                 Size
  );

/**
  Start the supplicant on the raw area the device tree describes
  ("edk2-sunxi,optee-rawfs": storage phandle, lun, offset, size).

  Connects the storage controller if its block device is not there yet,
  checks the area against the device's GPT (outside the GPT structures and
  every partition), calls OpteeSuppStart and installs
  gOpteeRawFsAreaProtocolGuid for the OS supplicant device.

  @retval EFI_SUCCESS        Started; the area protocol is installed.
  @retval EFI_UNSUPPORTED    No (enabled) raw area node: the fTPM keeps its NV in RAM.
  @retval EFI_NOT_FOUND      Node incomplete, or no block device on the controller.
  @retval EFI_ACCESS_DENIED  The area overlaps the GPT or a partition.
  @retval other              As OpteeSuppStart, or GPT read errors.
**/
EFI_STATUS
EFIAPI
OpteeSuppStartFromDt (
  VOID
  );

/**
  Find the storage device the raw area node ("edk2-sunxi,optee-rawfs")
  names: the whole device (SD, eMMC or the UFS LUN) on the node's
  controller, connected first if its block device is not there yet. It is
  the boot medium: BOOT0 and the boot_package are on the same device.
  Nothing is read from or written to the device.

  @param[out] Handle      Handle of the whole-device block I/O (optional).
  @param[out] BlockIo     The whole-device block I/O.
  @param[out] AreaOffset  Raw area start, bytes from the start of the device.
  @param[out] AreaSize    Raw area size in bytes.

  @retval EFI_SUCCESS      Found.
  @retval EFI_UNSUPPORTED  No (enabled) raw area node.
  @retval EFI_NOT_FOUND    Node incomplete, or no block device on the controller.
**/
EFI_STATUS
EFIAPI
OpteeSuppDtFindStorage (
  OUT EFI_HANDLE             *Handle      OPTIONAL,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo,
  OUT UINT64                 *AreaOffset,
  OUT UINT64                 *AreaSize
  );

/**
  Check a byte range of a whole device against its primary GPT: the GPT
  must be valid and the range must lie in the usable LBA range, past the
  partition entry array and outside every partition.

  @param[in]  BlockIo   The whole device.
  @param[in]  Offset    Range start in bytes; a multiple of the block size.
  @param[in]  Size      Range size in bytes; a non-zero multiple of the block size.
  @param[out] DiskGuid  The GPT DiskGUID (optional).

  @retval EFI_SUCCESS            The range is free.
  @retval EFI_INVALID_PARAMETER  Offset or Size not block aligned, or Size zero.
  @retval EFI_VOLUME_CORRUPTED   No valid primary GPT.
  @retval EFI_ACCESS_DENIED      The range overlaps the GPT or a partition.
  @retval other                  Read errors.
**/
EFI_STATUS
EFIAPI
OpteeSuppDtCheckArea (
  IN  EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN  UINT64                 Offset,
  IN  UINT64                 Size,
  OUT EFI_GUID               *DiskGuid  OPTIONAL
  );

/**
  Write the TPM NV back to the raw area if it is dirty.

  @retval EFI_SUCCESS     Written (or nothing to write).
  @retval EFI_NOT_STARTED OpteeSuppStart has not succeeded.
  @retval other           The TA reported an error (NV stays dirty in the TA).
**/
EFI_STATUS
EFIAPI
OpteeSuppFlush (
  VOID
  );

#include <Protocol/OpteeSupplicant.h>

/**
  Open a session on the supplicant's OP-TEE client (RPCs served), started by
  this module or another one (gOpteeSupplicantProtocolGuid). Boot services only.

  @retval  TEE result; 0xFFFF0007 (TEE_ERROR_BAD_STATE) when no supplicant runs.
**/
UINT32
EFIAPI
OpteeSuppOpenSession (
  IN  CONST UINT8  Uuid[16],
  OUT UINT32       *Session,
  OUT UINT32       *Origin
  );

/**
  Invoke Func on Session through the supplicant's client. Boot services only.

  @retval  TEE result; 0xFFFF0007 when no supplicant runs.
**/
UINT32
EFIAPI
OpteeSuppInvoke (
  IN     UINT32            Session,
  IN     UINT32            Func,
  IN OUT OPTEE_SUPP_PARAM  *Params,
  IN     UINT32            Count,
  OUT    UINT32            *Origin
  );

/**
  Invoke Func (no parameters) on Session on every flush (OpteeSuppFlush,
  ReadyToBoot), after the fTPM NV.

  @retval EFI_SUCCESS           Registered.
  @retval EFI_NOT_STARTED       No supplicant runs.
  @retval EFI_OUT_OF_RESOURCES  Too many registered.
**/
EFI_STATUS
EFIAPI
OpteeSuppAddFlush (
  IN UINT32  Session,
  IN UINT32  Func
  );

/**
  The part of OP-TEE's static SHM kept for the firmware's runtime OP-TEE
  client (StMM variable calls while the OS runs). Neither this supplicant
  nor the OS supplicant uses it. Needs no started supplicant.

  @retval EFI_SUCCESS    *Base, *Size: page aligned.
  @retval EFI_NOT_FOUND  No OP-TEE or no usable static SHM.
**/
EFI_STATUS
EFIAPI
OpteeSuppGetRuntimeShm (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  );

#endif
