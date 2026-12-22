/** @file
  UEFI REE FS supplicant for the OP-TEE fTPM (see OpteeSupplicantLib.h).

  The OP-TEE message ABI, the RPC loop and the raw-area file store are the
  portable OpteeRawFs sources (OpteeMsgClient, OpteeSuppFs, OpteeRawFs),
  shared with the Windows supplicant; this file supplies the SMC, the
  static shared-memory window and the block device.

  Shared memory: OPTEE_SMC_GET_SHM_CONFIG gives OP-TEE's static SHM; the
  fTPM CRB window ("edk2-sunxi,optee-ftpm-crb" reg) lives in it and is left
  out, and so is its last SUPP_RUNTIME_SHM, which belongs to the firmware's
  runtime OP-TEE client (OpteeSuppGetRuntimeShm: StMM variables while the OS
  runs). The rest is this supplicant's, and the OS supplicant's after
  ExitBootServices. UEFI runs identity mapped, so physical addresses are
  used as is.

  One supplicant per boot: the first module to start it installs
  gOpteeSupplicantProtocolGuid, and the library in any other module
  forwards to that instead of mounting the area again.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/OpteeSupplicantLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/OpteeSupplicant.h>

#include "../OpteeRawFs/OpteeMsgClient.h"
#include "OpteeSupplicantLibInternal.h"

#define OPTEE_SMC_CALLS_UID     0xBF00FF01
#define OPTEE_SMC_GET_SHM_CONFIG  0xB2000007
#define OPTEE_SMC_SHM_CACHED    1

#define TA_FTPM_NV_FLUSH        2

#define SUPP_MIN_SHM            SIZE_64KB
#define SUPP_RUNTIME_SHM        SIZE_64KB
#define SUPP_MAX_FLUSH          4

#define SUPP_TEE_ERROR_BAD_STATE  0xFFFF0007u

// The protocol's parameter is OMC_USER_PARAM; callers need not see that header.
STATIC_ASSERT (sizeof (OPTEE_SUPP_PARAM) == sizeof (OMC_USER_PARAM), "OPTEE_SUPP_PARAM size");
STATIC_ASSERT (OFFSET_OF (OPTEE_SUPP_PARAM, A) == OFFSET_OF (OMC_USER_PARAM, a), "OPTEE_SUPP_PARAM.A");
STATIC_ASSERT (OFFSET_OF (OPTEE_SUPP_PARAM, Buffer) == OFFSET_OF (OMC_USER_PARAM, buf), "OPTEE_SUPP_PARAM.Buffer");
STATIC_ASSERT (OFFSET_OF (OPTEE_SUPP_PARAM, Size) == OFFSET_OF (OMC_USER_PARAM, size), "OPTEE_SUPP_PARAM.Size");

// bc50d971-d4c9-42c4-82cb-343fb7f37896, as the octets OP-TEE expects
STATIC CONST UINT8  mFtpmUuid[16] = {
  0xBC, 0x50, 0xD9, 0x71, 0xD4, 0xC9, 0x42, 0xC4,
  0x82, 0xCB, 0x34, 0x3F, 0xB7, 0xF3, 0x78, 0x96
};

STATIC CONST CHAR8 *CONST  mCrbCompatible[] = {
  "edk2-sunxi,optee-ftpm-crb",
  NULL
};

typedef struct {
  EFI_BLOCK_IO_PROTOCOL    *BlockIo;
  EFI_LBA                  FirstLba;      // of the area, in device blocks
  UINT32                   Ratio;         // device blocks per RAWFS_BLOCK
} SUPP_DEVICE;

STATIC SUPP_DEVICE  mDevice;
STATIC RAWFS        *mFs;
STATIC OMC          *mOmc;
STATIC UINT32       mSession;
STATIC BOOLEAN      mStarted;
STATIC EFI_EVENT    mReadyToBootEvent;
STATIC EFI_EVENT    mExitBootServicesEvent;
STATIC UINT64       mShmBase;
STATIC UINT64       mShmSize;

// Sessions to flush with the fTPM NV (OpteeSuppAddFlush).
STATIC struct {
  UINT32    Session;
  UINT32    Func;
} mFlush[SUPP_MAX_FLUSH];
STATIC UINTN  mFlushCount;

// The supplicant another module started (this instance forwards to it).
STATIC OPTEE_SUPPLICANT_PROTOCOL  *mRemote;

VOID
OpteeSuppGetShm (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  )
{
  *Base = mShmBase;
  *Size = mShmSize;
}

STATIC
VOID
SuppSmc (
  IN VOID      *Ctx,
  IN uint64_t  Regs[8]       // OMC_OPS uses <stdint.h> types
  )
{
  ARM_SMC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = (UINTN)Regs[0];
  Args.Arg1 = (UINTN)Regs[1];
  Args.Arg2 = (UINTN)Regs[2];
  Args.Arg3 = (UINTN)Regs[3];
  Args.Arg4 = (UINTN)Regs[4];
  Args.Arg5 = (UINTN)Regs[5];
  Args.Arg6 = (UINTN)Regs[6];
  Args.Arg7 = (UINTN)Regs[7];
  ArmCallSmc (&Args);
  Regs[0] = Args.Arg0;
  Regs[1] = Args.Arg1;
  Regs[2] = Args.Arg2;
  Regs[3] = Args.Arg3;
  Regs[4] = Args.Arg4;
  Regs[5] = Args.Arg5;
  Regs[6] = Args.Arg6;
  Regs[7] = Args.Arg7;
}

STATIC
VOID
SuppSleep (
  IN VOID    *Ctx,
  IN UINT32  Ms
  )
{
  gBS->Stall ((UINTN)Ms * 1000);
}

STATIC
int
SuppRead (
  IN  VOID      *Ctx,
  IN  uint32_t  Lba,
  IN  uint32_t  Count,
  OUT VOID      *Buffer
  )
{
  SUPP_DEVICE  *D = Ctx;
  EFI_STATUS   Status;

  Status = D->BlockIo->ReadBlocks (D->BlockIo, D->BlockIo->Media->MediaId,
             D->FirstLba + (EFI_LBA)Lba * D->Ratio, (UINTN)Count * RAWFS_BLOCK, Buffer);
  return EFI_ERROR (Status) ? RAWFS_EIO : RAWFS_OK;
}

STATIC
int
SuppWrite (
  IN VOID        *Ctx,
  IN uint32_t    Lba,
  IN uint32_t    Count,
  IN CONST VOID  *Buffer
  )
{
  SUPP_DEVICE  *D = Ctx;
  EFI_STATUS   Status;

  Status = D->BlockIo->WriteBlocks (D->BlockIo, D->BlockIo->Media->MediaId,
             D->FirstLba + (EFI_LBA)Lba * D->Ratio, (UINTN)Count * RAWFS_BLOCK, (VOID *)Buffer);
  if (!EFI_ERROR (Status)) {
    // OpteeRawFs orders its writes (data, then the table) for power cuts.
    Status = D->BlockIo->FlushBlocks (D->BlockIo);
  }

  return EFI_ERROR (Status) ? RAWFS_EIO : RAWFS_OK;
}

STATIC
BOOLEAN
OpteePresent (
  VOID
  )
{
  ARM_SMC_ARGS  Args;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = OPTEE_SMC_CALLS_UID;
  ArmCallSmc (&Args);
  // 384fb3e0-e7f8-11e3-af63-0002a5d5c51b
  return ((UINT32)Args.Arg0 == 0x384FB3E0) && ((UINT32)Args.Arg1 == 0xE7F811E3) &&
         ((UINT32)Args.Arg2 == 0xAF630002) && ((UINT32)Args.Arg3 == 0xA5D5C51B);
}

/* OP-TEE's static SHM minus the fTPM CRB window, page aligned. */
STATIC
EFI_STATUS
GetFullShmWindow (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  )
{
  ARM_SMC_ARGS  Args;
  CONST VOID    *Fdt;
  INT32         Node;
  UINT64        Start, End, CrbBase, CrbSize, CrbEnd;

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = OPTEE_SMC_GET_SHM_CONFIG;
  ArmCallSmc (&Args);
  if ((Args.Arg0 != 0) || (Args.Arg3 != OPTEE_SMC_SHM_CACHED) || (Args.Arg2 == 0)) {
    DEBUG ((DEBUG_ERROR, "%a: no cached static SHM (0x%lx 0x%lx+0x%lx)\n", __func__,
      (UINT64)Args.Arg0, (UINT64)Args.Arg1, (UINT64)Args.Arg2));
    return EFI_NOT_FOUND;
  }

  Start = ALIGN_VALUE (Args.Arg1, EFI_PAGE_SIZE);
  End   = (Args.Arg1 + Args.Arg2) & ~(UINT64)EFI_PAGE_MASK;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt != NULL) {
    Node = FdtHelperFindCompatible (Fdt, -1, mCrbCompatible, NULL);
    if ((Node >= 0) && !EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &CrbBase, &CrbSize)) && (CrbSize != 0)) {
      CrbEnd = ALIGN_VALUE (CrbBase + CrbSize, EFI_PAGE_SIZE);
      if ((CrbBase < End) && (CrbEnd > Start)) {
        // Keep the larger side of the CRB window.
        if ((CrbBase > Start ? CrbBase - Start : 0) >= (End > CrbEnd ? End - CrbEnd : 0)) {
          End = CrbBase & ~(UINT64)EFI_PAGE_MASK;
        } else {
          Start = CrbEnd;
        }
      }
    }
  }

  if ((End <= Start) || (End - Start < SUPP_MIN_SHM + SUPP_RUNTIME_SHM)) {
    DEBUG ((DEBUG_ERROR, "%a: static SHM too small after the CRB window\n", __func__));
    return EFI_NOT_FOUND;
  }

  *Base = Start;
  *Size = End - Start;
  return EFI_SUCCESS;
}

/* The supplicant's window: the full one without its runtime tail. */
STATIC
EFI_STATUS
GetShmWindow (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  )
{
  EFI_STATUS  Status;

  Status = GetFullShmWindow (Base, Size);
  if (!EFI_ERROR (Status)) {
    *Size -= SUPP_RUNTIME_SHM;
  }

  return Status;
}

EFI_STATUS
EFIAPI
OpteeSuppGetRuntimeShm (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  )
{
  EFI_STATUS  Status;
  UINT64      FullBase, FullSize;

  if (!OpteePresent ()) {
    return EFI_NOT_FOUND;
  }

  Status = GetFullShmWindow (&FullBase, &FullSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Base = FullBase + FullSize - SUPP_RUNTIME_SHM;
  *Size = SUPP_RUNTIME_SHM;
  return EFI_SUCCESS;
}

/* Both table blocks all 0x00 or all 0xFF: a never-written area. */
STATIC
BOOLEAN
AreaBlank (
  VOID
  )
{
  UINT8    *Buf;
  UINTN    Index;
  BOOLEAN  Blank;

  Buf = AllocatePool (2 * RAWFS_BLOCK);
  if ((Buf == NULL) || (SuppRead (&mDevice, 0, 2, Buf) != RAWFS_OK)) {
    if (Buf != NULL) {
      FreePool (Buf);
    }

    return FALSE;
  }

  Blank = TRUE;
  for (Index = 1; Index < 2 * RAWFS_BLOCK; Index++) {
    if (Buf[Index] != Buf[0]) {
      Blank = FALSE;
      break;
    }
  }

  Blank = Blank && ((Buf[0] == 0x00) || (Buf[0] == 0xFF));
  FreePool (Buf);
  return Blank;
}

STATIC
EFI_STATUS
TeeToEfi (
  IN UINT32  Ret
  )
{
  switch (Ret) {
    case 0:
      return EFI_SUCCESS;
    case SUPP_TEE_ERROR_ITEM_NOT_FOUND:
      return EFI_NOT_FOUND;
    case SUPP_TEE_ERROR_OUT_OF_MEMORY:
      return EFI_OUT_OF_RESOURCES;
    case SUPP_TEE_ERROR_BAD_PARAMS:
      return EFI_INVALID_PARAMETER;
    case OMC_TEE_ERROR_BUSY:
      return EFI_NOT_READY;
    default:
      return EFI_DEVICE_ERROR;
  }
}

/* The protocol, as the owner implements it. */
STATIC
UINT32
EFIAPI
LocalOpenSession (
  IN  CONST UINT8  Uuid[16],
  OUT UINT32       *Session,
  OUT UINT32       *Origin
  )
{
  if (!mStarted) {
    return SUPP_TEE_ERROR_BAD_STATE;
  }

  return omc_open_session (mOmc, Uuid, NULL, 0, Session, Origin);
}

STATIC
UINT32
EFIAPI
LocalInvoke (
  IN     UINT32            Session,
  IN     UINT32            Func,
  IN OUT OPTEE_SUPP_PARAM  *Params,
  IN     UINT32            Count,
  OUT    UINT32            *Origin
  )
{
  if (!mStarted) {
    return SUPP_TEE_ERROR_BAD_STATE;
  }

  return omc_invoke (mOmc, Session, Func, (OMC_USER_PARAM *)Params, Count, Origin);
}

STATIC
EFI_STATUS
EFIAPI
LocalAddFlush (
  IN UINT32  Session,
  IN UINT32  Func
  )
{
  if (mFlushCount >= SUPP_MAX_FLUSH) {
    return EFI_OUT_OF_RESOURCES;
  }

  mFlush[mFlushCount].Session = Session;
  mFlush[mFlushCount].Func    = Func;
  mFlushCount++;
  return EFI_SUCCESS;
}

/* The fTPM NV, then every registered session; the first error is returned. */
STATIC
EFI_STATUS
EFIAPI
LocalFlush (
  VOID
  )
{
  UINT32      Ret, Origin;
  UINTN       Index;
  EFI_STATUS  Status;

  if (!mStarted) {
    return EFI_NOT_STARTED;
  }

  Origin = 0;
  Ret    = omc_invoke (mOmc, mSession, TA_FTPM_NV_FLUSH, NULL, 0, &Origin);
  if (Ret != 0) {
    DEBUG ((DEBUG_ERROR, "%a: NV flush 0x%x (origin %u)\n", __func__, Ret, Origin));
  }

  Status = TeeToEfi (Ret);
  for (Index = 0; Index < mFlushCount; Index++) {
    Origin = 0;
    Ret    = omc_invoke (mOmc, mFlush[Index].Session, mFlush[Index].Func, NULL, 0, &Origin);
    if (Ret != 0) {
      DEBUG ((DEBUG_ERROR, "%a: session %u func 0x%x: 0x%x (origin %u)\n", __func__,
        mFlush[Index].Session, mFlush[Index].Func, Ret, Origin));
      if (!EFI_ERROR (Status)) {
        Status = TeeToEfi (Ret);
      }
    }
  }

  return Status;
}

STATIC OPTEE_SUPPLICANT_PROTOCOL  mProtocol = {
  LocalOpenSession,
  LocalInvoke,
  LocalAddFlush,
  LocalFlush
};

/* TRUE: another module runs the supplicant; mRemote is its interface. */
BOOLEAN
OpteeSuppFindRemote (
  VOID
  )
{
  if (mStarted) {
    return FALSE;
  }

  if (mRemote == NULL) {
    if (EFI_ERROR (gBS->LocateProtocol (&gOpteeSupplicantProtocolGuid, NULL, (VOID **)&mRemote))) {
      mRemote = NULL;
    }
  }

  return mRemote != NULL;
}

EFI_STATUS
EFIAPI
OpteeSuppFlush (
  VOID
  )
{
  if (OpteeSuppFindRemote ()) {
    return mRemote->Flush ();
  }

  return LocalFlush ();
}

UINT32
EFIAPI
OpteeSuppOpenSession (
  IN  CONST UINT8  Uuid[16],
  OUT UINT32       *Session,
  OUT UINT32       *Origin
  )
{
  if (OpteeSuppFindRemote ()) {
    return mRemote->OpenSession (Uuid, Session, Origin);
  }

  return LocalOpenSession (Uuid, Session, Origin);
}

UINT32
EFIAPI
OpteeSuppInvoke (
  IN     UINT32            Session,
  IN     UINT32            Func,
  IN OUT OPTEE_SUPP_PARAM  *Params,
  IN     UINT32            Count,
  OUT    UINT32            *Origin
  )
{
  if (OpteeSuppFindRemote ()) {
    return mRemote->Invoke (Session, Func, Params, Count, Origin);
  }

  return LocalInvoke (Session, Func, Params, Count, Origin);
}

EFI_STATUS
EFIAPI
OpteeSuppAddFlush (
  IN UINT32  Session,
  IN UINT32  Func
  )
{
  if (OpteeSuppFindRemote ()) {
    return mRemote->AddFlush (Session, Func);
  }

  if (!mStarted) {
    return EFI_NOT_STARTED;
  }

  return LocalAddFlush (Session, Func);
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  OpteeSuppFlush ();
}

/*
  Close the session for the OS supplicant. Only SMCs here: the FS back end
  is detached first, so a stray FS RPC is refused instead of touching the
  block device, which may already be stopped.
*/
STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (!mStarted) {
    return;
  }

  mOmc->fs.fs = NULL;
  omc_close_session (mOmc, mSession);
  mStarted = FALSE;
}

EFI_STATUS
EFIAPI
OpteeSuppStart (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN UINT64                 Offset,
  IN UINT64                 Size
  )
{
  EFI_STATUS  Status;
  UINT32      BlockSize, Ret, Origin;
  UINT64      ShmBase, ShmSize;
  EFI_HANDLE  Handle;
  int         R;

  if (mStarted || OpteeSuppFindRemote ()) {
    return EFI_ALREADY_STARTED;
  }

  if ((BlockIo == NULL) || (BlockIo->Media == NULL) || !BlockIo->Media->MediaPresent ||
      BlockIo->Media->ReadOnly || BlockIo->Media->LogicalPartition)
  {
    return EFI_INVALID_PARAMETER;
  }

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize == 0) || (BlockSize > RAWFS_BLOCK) || ((RAWFS_BLOCK % BlockSize) != 0) ||
      ((Offset % RAWFS_BLOCK) != 0) || ((Size % RAWFS_BLOCK) != 0) ||
      (Size < 2 * RAWFS_BLOCK) || (Size > (UINT64)RAWFS_MAX_BLOCKS * RAWFS_BLOCK) ||
      (DivU64x32 (Offset + Size, BlockSize) > BlockIo->Media->LastBlock + 1))
  {
    DEBUG ((DEBUG_ERROR, "%a: bad area 0x%lx+0x%lx (block %u, last %lu)\n", __func__,
      Offset, Size, BlockSize, BlockIo->Media->LastBlock));
    return EFI_INVALID_PARAMETER;
  }

  if (!OpteePresent ()) {
    return EFI_NOT_FOUND;
  }

  Status = GetShmWindow (&ShmBase, &ShmSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  mDevice.BlockIo  = BlockIo;
  mDevice.FirstLba = DivU64x32 (Offset, BlockSize);
  mDevice.Ratio    = RAWFS_BLOCK / BlockSize;

  if (mFs == NULL) {
    mFs  = AllocateZeroPool (sizeof (*mFs));
    mOmc = AllocateZeroPool (sizeof (*mOmc));
    if ((mFs == NULL) || (mOmc == NULL)) {
      return EFI_OUT_OF_RESOURCES;
    }
  }

  {
    CONST RAWFS_DEV  Dev = { &mDevice, SuppRead, SuppWrite };

    R = rawfs_mount (mFs, &Dev, (uint32_t)(Size / RAWFS_BLOCK), 0);
    if (R == RAWFS_ENOENT) {
      if (!AreaBlank ()) {
        DEBUG ((DEBUG_ERROR, "%a: area 0x%lx+0x%lx is not blank and has no table; not formatting\n",
          __func__, Offset, Size));
        return EFI_VOLUME_CORRUPTED;
      }

      DEBUG ((DEBUG_INFO, "%a: formatting blank area 0x%lx+0x%lx\n", __func__, Offset, Size));
      R = rawfs_mount (mFs, &Dev, (uint32_t)(Size / RAWFS_BLOCK), 1);
    }
  }

  if (R != RAWFS_OK) {
    DEBUG ((DEBUG_ERROR, "%a: mount %d\n", __func__, R));
    return (R == RAWFS_EIO) ? EFI_DEVICE_ERROR : EFI_VOLUME_CORRUPTED;
  }

  {
    CONST OMC_OPS  Ops = { NULL, SuppSmc, NULL, SuppSleep };

    omc_init (mOmc, &Ops, ShmBase, (VOID *)(UINTN)ShmBase, ShmSize, mFs);
  }

  Origin = 0;
  Ret    = omc_open_session (mOmc, mFtpmUuid, NULL, 0, &mSession, &Origin);
  if (Ret != 0) {
    DEBUG ((DEBUG_ERROR, "%a: open fTPM TA 0x%x (origin %u)\n", __func__, Ret, Origin));
    return (Ret == SUPP_TEE_ERROR_ITEM_NOT_FOUND) ? EFI_NOT_FOUND : TeeToEfi (Ret);
  }

  mStarted = TRUE;
  mShmBase = ShmBase;
  mShmSize = ShmSize;
  Status   = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnReadyToBoot, NULL,
                                 &gEfiEventReadyToBootGuid, &mReadyToBootEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_NOTIFY, OnExitBootServices, NULL,
                                 &gEfiEventExitBootServicesGuid, &mExitBootServicesEvent);
  }

  if (!EFI_ERROR (Status)) {
    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gOpteeSupplicantProtocolGuid, &mProtocol, NULL);
  }

  ASSERT_EFI_ERROR (Status);
  DEBUG ((DEBUG_INFO, "%a: fTPM NV in raw area 0x%lx+0x%lx, SHM 0x%lx+0x%lx, session %u\n",
    __func__, Offset, Size, ShmBase, ShmSize, mSession));
  return EFI_SUCCESS;
}
