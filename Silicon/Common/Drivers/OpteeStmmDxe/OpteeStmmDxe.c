/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file
  UEFI variables in OP-TEE's StandaloneMm (StMM) secure partition.

  Produces EFI_MM_COMMUNICATION2_PROTOCOL over the OP-TEE message ABI: a
  session to the StMM pseudo TA (PTA_STMM_UUID), command COMMUNICATE with
  the MM communicate buffer as a TMEM INOUT parameter. VariableSmmRuntimeDxe
  sits on top and is the variable driver; StMM keeps the store as a REE FS
  object in the raw area the fTPM NV also uses.

  Boot time: the session is opened, and every call made, through the UEFI
  supplicant (OpteeSupplicantLib), which serves OP-TEE's REE FS RPCs: StMM
  reads the whole store when it starts. OP-TEE (CFG_STMM_SUNXI_VAR_CACHE)
  keeps the store in secure memory and only marks writes dirty; the
  supplicant flushes it (PTA_STMM_CMD_SUNXI_FLUSH) at ReadyToBoot and this
  driver before a ResetSystem during boot.

  Runtime: the OS calls the variable services, nobody can serve storage
  RPCs, and StMM's writes need none. Calls go through this driver's own
  OP-TEE client over the static SHM tail OpteeSuppGetRuntimeShm keeps for
  it (mapped for the runtime services). Writes stay dirty in OP-TEE until
  the OS supplicant (sunxi_optee, RADXA040) flushes them.

  Ordering: StMM must read the store before the variable architectural
  protocols exist, and the UFS / SD stack are UEFI drivers that wait for all
  of those. They link EarlyUefiDriverEntryPoint, whose depex is only the
  CPU, timer and metronome architectural protocols, so they load before;
  this driver has the same depex and comes after them in the FV.

  Without OP-TEE, StMM or the raw area this driver installs
  gOpteeStmmAbsentProtocolGuid instead, the depex of the RAM-backed
  VariableRuntimeDxe (StmmAbsentDepexLib), so the board still boots.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/OpteeSupplicantLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeLib.h>
#include <Protocol/DxeMmReadyToLock.h>
#include <Protocol/MmCommunication2.h>
#include <Protocol/ResetNotification.h>
#include <Protocol/SmmVariable.h>
#include <Guid/SmmVariableCommon.h>

#include "../../Library/OpteeRawFs/OpteeMsgClient.h"

// ed32d533-99e6-4209-9cc0-2d72cdd998a7 (optee_os pta_stmm.h), as octets
STATIC CONST UINT8  mStmmUuid[16] = {
  0xED, 0x32, 0xD5, 0x33, 0x99, 0xE6, 0x42, 0x09,
  0x9C, 0xC0, 0x2D, 0x72, 0xCD, 0xD9, 0x98, 0xA7
};

#define PTA_STMM_CMD_COMMUNICATE   0
#define PTA_STMM_CMD_SUNXI_FLUSH   0x53580001

// optee_os stmm_sp.c stmm_ns_comm_buf_size: larger buffers are refused.
#define STMM_COMM_BUFFER_MAX       (4 * EFI_PAGE_SIZE)

#define TEE_ERROR_ITEM_NOT_FOUND   0xFFFF0008u
#define TEE_ERROR_EXCESS_DATA      0xFFFF000Bu
#define TEE_ERROR_SHORT_BUFFER     0xFFFF0010u
#define TEE_ERROR_OUT_OF_MEMORY    0xFFFF000Cu

STATIC UINT32     mSession;
STATIC BOOLEAN    mReady;
STATIC BOOLEAN    mAtRuntime;
STATIC UINT64     mRtShmPa;
STATIC UINT64     mRtShmSize;
STATIC VOID       *mRtShmVa;
STATIC OMC        mRtOmc;
STATIC EFI_EVENT  mExitBootServicesEvent;
STATIC EFI_EVENT  mVirtualAddressChangeEvent;

STATIC
VOID
RtSmc (
  IN VOID      *Ctx,
  IN uint64_t  Regs[8]
  )
{
  ARM_SMC_ARGS  Args;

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

/*
  One COMMUNICATE through the runtime client. omc_init runs every time: it
  stores RtSmc's address, taken here PC relative, so the client needs no
  pointer conversion beyond the SHM mapping; and no allocation outlives a
  call.
*/
STATIC
UINT32
RtInvoke (
  IN OUT OMC_USER_PARAM  *Params,
  OUT    UINT32          *Origin
  )
{
  CONST OMC_OPS  Ops = { NULL, RtSmc, NULL, NULL };

  omc_init (&mRtOmc, &Ops, mRtShmPa, mRtShmVa, mRtShmSize, NULL);
  //
  // The OS calls runtime services with interrupts masked: a preemptible
  // OP-TEE call would return FOREIGN_INTR for a pending interrupt, which
  // nobody can serve before the call returns, forever.
  //
  return omc_invoke_nopreempt (&mRtOmc, mSession, PTA_STMM_CMD_COMMUNICATE, Params, 2, Origin);
}

/**
  EFI_MM_COMMUNICATION2_PROTOCOL.Communicate. The buffer is copied through
  shared memory; StMM's response replaces it in place.
**/
STATIC
EFI_STATUS
EFIAPI
StmmCommunicate (
  IN CONST EFI_MM_COMMUNICATION2_PROTOCOL  *This,
  IN OUT VOID                              *CommBufferPhysical,
  IN OUT VOID                              *CommBufferVirtual,
  IN OUT UINTN                             *CommSize OPTIONAL
  )
{
  EFI_MM_COMMUNICATE_HEADER  *Header;
  OMC_USER_PARAM             Params[2];
  UINTN                      Size, MinSize;
  UINT32                     Ret, Origin;

  if (!mReady || (CommBufferVirtual == NULL) || (CommBufferPhysical == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  // The caller's view: identity mapped at boot, virtual once the OS runs.
  Header  = mAtRuntime ? CommBufferVirtual : CommBufferPhysical;
  MinSize = OFFSET_OF (EFI_MM_COMMUNICATE_HEADER, Data) + (UINTN)Header->MessageLength;
  if (MinSize < Header->MessageLength) {
    return EFI_INVALID_PARAMETER;
  }

  Size = ((CommSize == NULL) || (*CommSize == 0)) ? MinSize : *CommSize;
  if (Size < MinSize) {
    return EFI_INVALID_PARAMETER;
  }

  if (Size > STMM_COMM_BUFFER_MAX) {
    if (CommSize != NULL) {
      *CommSize = STMM_COMM_BUFFER_MAX;
    }

    return EFI_BAD_BUFFER_SIZE;
  }

  ZeroMem (Params, sizeof (Params));
  Params[0].attr = OMC_ATTR_TMEM_INOUT;
  Params[0].buf  = Header;
  Params[0].size = Size;
  Params[1].attr = OMC_ATTR_VALUE_OUTPUT;

  Origin = 0;
  if (mAtRuntime) {
    Ret = RtInvoke (Params, &Origin);
  } else {
    Ret = OpteeSuppInvoke (mSession, PTA_STMM_CMD_COMMUNICATE, (OPTEE_SUPP_PARAM *)Params, 2, &Origin);
  }

  switch (Ret) {
    case 0:
      return EFI_SUCCESS;
    case TEE_ERROR_EXCESS_DATA:
    case TEE_ERROR_SHORT_BUFFER:
      if (CommSize != NULL) {
        *CommSize = STMM_COMM_BUFFER_MAX;
      }

      return EFI_BAD_BUFFER_SIZE;
    case TEE_ERROR_OUT_OF_MEMORY:
      return EFI_OUT_OF_RESOURCES;
    default:
      if (!mAtRuntime) {
        DEBUG ((DEBUG_ERROR, "%a: 0x%x (origin %u)\n", __func__, Ret, Origin));
      }

      return EFI_DEVICE_ERROR;
  }
}

STATIC EFI_MM_COMMUNICATION2_PROTOCOL  mMmCommunication2 = {
  StmmCommunicate
};

/* Tell StMM about a DXE event (as ArmPkg MmCommunicationDxe does). */
STATIC
VOID
SendEvent (
  IN CONST EFI_GUID  *Guid
  )
{
  EFI_MM_COMMUNICATE_HEADER  Header;
  UINTN                      Size;

  CopyGuid (&Header.HeaderGuid, Guid);
  Header.MessageLength = 1;
  Header.Data[0]       = 0;
  Size                 = sizeof (Header);
  StmmCommunicate (&mMmCommunication2, &Header, &Header, &Size);
}

STATIC
VOID
EFIAPI
OnGuidedEvent (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SendEvent (Context);
}

STATIC
VOID
EFIAPI
OnReadyToLock (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SendEvent (&gEfiDxeMmReadyToLockProtocolGuid);
}

/*
  From here on only the runtime client: the supplicant closes its session
  at ExitBootServices too, in an order this driver does not control.
  StMM needs no storage RPC for the event (its writes stay in the cache).
*/
STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  mAtRuntime = TRUE;
  SendEvent (&gEfiEventExitBootServicesGuid);
}

STATIC
VOID
EFIAPI
OnVirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, &mRtShmVa);
}

/* A ResetSystem during boot: write the variables back first. */
STATIC
VOID
EFIAPI
OnResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  if (!mAtRuntime) {
    OpteeSuppFlush ();
  }
}

STATIC
VOID
EFIAPI
OnResetNotificationReady (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_RESET_NOTIFICATION_PROTOCOL  *Reset;

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiResetNotificationProtocolGuid, NULL, (VOID **)&Reset))) {
    Reset->RegisterResetNotify (Reset, OnResetSystem);
    gBS->CloseEvent (Event);
  }
}

/*
  The runtime SHM must be in the OS's runtime mapping. Windows maps only
  runtime code/data and MMIO for SetVirtualAddressMap: reserved memory with
  EFI_MEMORY_RUNTIME is left out, ConvertPointer then keeps the physical
  address and the first runtime call faults (bugcheck 0x1A/0x4477). So the
  window becomes EfiRuntimeServicesData: write-back, mapped by every OS, and
  never handed out as free memory.
*/
STATIC
EFI_STATUS
MapRuntimeShm (
  VOID
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_PHYSICAL_ADDRESS             Pa;
  UINTN                            Pages;
  EFI_STATUS                       Status;

  Pages  = EFI_SIZE_TO_PAGES (mRtShmSize);
  Status = gDS->GetMemorySpaceDescriptor (mRtShmPa, &Desc);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((DEBUG_INFO, "OpteeStmmDxe: runtime SHM GCD type %d, %lx+%lx\n",
    Desc.GcdMemoryType, Desc.BaseAddress, Desc.Length));

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeReserved) {
    Status = gDS->RemoveMemorySpace (mRtShmPa, mRtShmSize);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Desc.GcdMemoryType = EfiGcdMemoryTypeNonExistent;
  }

  if (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (EfiGcdMemoryTypeSystemMemory, mRtShmPa, mRtShmSize,
                    EFI_MEMORY_WB | EFI_MEMORY_XP | EFI_MEMORY_RUNTIME);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  } else if (Desc.GcdMemoryType == EfiGcdMemoryTypeSystemMemory) {
    //
    // Already allocated (reserved by the platform): release it and take it
    // back at once as runtime data, nothing allocates in between.
    //
    if ((Desc.Capabilities & EFI_MEMORY_RUNTIME) == 0) {
      Status = gDS->SetMemorySpaceCapabilities (mRtShmPa, mRtShmSize,
                      Desc.Capabilities | EFI_MEMORY_RUNTIME);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }

    gBS->FreePages (mRtShmPa, Pages);
  } else {
    return EFI_UNSUPPORTED;
  }

  Pa     = mRtShmPa;
  Status = gBS->AllocatePages (AllocateAddress, EfiRuntimeServicesData, Pages, &Pa);
  if (EFI_ERROR (Status)) {
    //
    // Keep the window away from the OS whatever happens.
    //
    Pa = mRtShmPa;
    gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType, Pages, &Pa);
    return Status;
  }

  return EFI_SUCCESS;
}

/* Everything works: StMM is up and VariableSmmRuntimeDxe can start. */
STATIC
EFI_STATUS
Publish (
  VOID
  )
{
  EFI_HANDLE  Handle;
  EFI_EVENT   Event;
  VOID        *Registration;
  EFI_STATUS  Status;

  mReady = TRUE;
  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiMmCommunication2ProtocolGuid,
                  &mMmCommunication2,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_NOTIFY, OnExitBootServices, NULL,
                  &gEfiEventExitBootServicesGuid, &mExitBootServicesEvent);
  ASSERT_EFI_ERROR (Status);
  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_NOTIFY, OnVirtualAddressChange, NULL,
                  &gEfiEventVirtualAddressChangeGuid, &mVirtualAddressChangeEvent);
  ASSERT_EFI_ERROR (Status);

  Event = EfiCreateProtocolNotifyEvent (&gEfiResetNotificationProtocolGuid, TPL_CALLBACK,
            OnResetNotificationReady, NULL, &Registration);
  ASSERT (Event != NULL);
  Event = EfiCreateProtocolNotifyEvent (&gEfiDxeMmReadyToLockProtocolGuid, TPL_CALLBACK,
            OnReadyToLock, NULL, &Registration);
  ASSERT (Event != NULL);
  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnGuidedEvent,
                  (VOID *)&gEfiEndOfDxeEventGroupGuid, &gEfiEndOfDxeEventGroupGuid, &Event);
  ASSERT_EFI_ERROR (Status);
  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnGuidedEvent,
                  (VOID *)&gEfiEventReadyToBootGuid, &gEfiEventReadyToBootGuid, &Event);
  ASSERT_EFI_ERROR (Status);

  // VariableSmmRuntimeDxe waits for these two: StMM serves both.
  Handle = NULL;
  return gBS->InstallMultipleProtocolInterfaces (
                &Handle,
                &gEfiSmmVariableProtocolGuid,
                NULL,
                &gSmmVariableWriteGuid,
                NULL,
                NULL
                );
}

/* Hand over to the RAM-backed variable driver. */
STATIC
VOID
GiveUp (
  IN CONST CHAR8  *Why,
  IN EFI_STATUS   Status
  )
{
  EFI_HANDLE  Handle;

  DEBUG ((DEBUG_WARN, "OpteeStmmDxe: %a (%r); UEFI variables stay in RAM\n", Why, Status));
  Handle = NULL;
  gBS->InstallMultipleProtocolInterfaces (&Handle, &gOpteeStmmAbsentProtocolGuid, NULL, NULL);
}

/*
  Start the supplicant (it needs the raw area's block device: the storage
  drivers load before this driver, see the ordering note above) and the
  StMM session.
*/
STATIC
VOID
Start (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      Ret, Origin;

  Status = OpteeSuppStartFromDt ();
  if (EFI_ERROR (Status)) {
    GiveUp ("no REE FS raw area supplicant", Status);
    return;
  }

  // StMM starts now: it reads the whole store through the supplicant.
  Origin = 0;
  Ret    = OpteeSuppOpenSession (mStmmUuid, &mSession, &Origin);
  if (Ret != 0) {
    DEBUG ((DEBUG_WARN, "OpteeStmmDxe: StMM session 0x%x (origin %u)\n", Ret, Origin));
    GiveUp ((Ret == TEE_ERROR_ITEM_NOT_FOUND) ? "OP-TEE has no StMM" : "StMM session", EFI_DEVICE_ERROR);
    return;
  }

  Status = OpteeSuppAddFlush (mSession, PTA_STMM_CMD_SUNXI_FLUSH);
  if (EFI_ERROR (Status)) {
    GiveUp ("flush registration", Status);
    return;
  }

  Status = Publish ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "OpteeStmmDxe: publish %r\n", Status));
    return;
  }

  DEBUG ((DEBUG_INFO, "OpteeStmmDxe: StMM session %u, runtime SHM 0x%lx+0x%lx\n",
    mSession, mRtShmPa, mRtShmSize));
}

EFI_STATUS
EFIAPI
OpteeStmmDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  Status = OpteeSuppGetRuntimeShm (&mRtShmPa, &mRtShmSize);
  if (EFI_ERROR (Status)) {
    GiveUp ("no OP-TEE static SHM", Status);
    return EFI_SUCCESS;
  }

  mRtShmVa = (VOID *)(UINTN)mRtShmPa;
  Status   = MapRuntimeShm ();
  if (EFI_ERROR (Status)) {
    GiveUp ("runtime SHM mapping", Status);
    return EFI_SUCCESS;
  }

  Start ();
  return EFI_SUCCESS;
}
