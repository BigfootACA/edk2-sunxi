/** @file
  Tpm2DeviceLib for the OP-TEE fTPM behind a CRB control area with the Arm
  SMC start method (TPM2 table StartMethod 11), the interface Windows
  tpm.sys uses on the same firmware.

  The device tree node "edk2-sunxi,optee-ftpm-crb" gives the CRB window
  ("reg": control area at 0, command / response buffers as the control area
  says) and "arm,smc-id" (yielding SMC, no arguments, x0 == 0 on success).
  A command: copy it to the command buffer, set CTRL_START, issue the SMC;
  OP-TEE runs the fTPM TA and clears CTRL_START before returning. There is
  no TPM unless OP-TEE answers OPTEE_SMC_CALLS_UID and the node is enabled,
  so boards without OP-TEE or the node run as before (Tcg2Dxe exits).

  The fTPM TA starts the TPM itself (TPM2_Startup), and the PCR / event-log
  state UEFI builds here is what Windows sees: nothing resets the TA between
  ExitBootServices and tpm.sys.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <IndustryStandard/Tpm20.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/OpteeSupplicantLib.h>
#include <Library/Tpm2DeviceLib.h>

#define OPTEE_SMC_CALLS_UID  0xBF00FF01

#pragma pack(1)
typedef struct {
  UINT32    Request;
  UINT32    Status;
  UINT32    Cancel;
  UINT32    Start;
  UINT32    IntEnable;
  UINT32    IntStatus;
  UINT32    CommandSize;
  UINT32    CommandAddressLow;
  UINT32    CommandAddressHigh;
  UINT32    ResponseSize;
  UINT64    ResponseAddress;
} FTPM_CRB_CONTROL;
#pragma pack()

#define CRB_STATUS_ERROR   BIT0
#define CRB_START_INVOKE   BIT0

STATIC CONST CHAR8 *CONST  mFtpmCompatible[] = {
  "edk2-sunxi,optee-ftpm-crb",
  NULL
};

STATIC INTN                       mProbed = -1;   // -1 unknown, 0 absent, 1 present
STATIC volatile FTPM_CRB_CONTROL  *mCrb;
STATIC UINT64                     mWindowBase;
STATIC UINT64                     mWindowSize;
STATIC UINT32                     mSmcId;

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

STATIC
BOOLEAN
FtpmProbe (
  VOID
  )
{
  CONST VOID    *Fdt;
  CONST UINT32  *Prop;
  INT32         Node, Length;

  if (mProbed >= 0) {
    return mProbed > 0;
  }

  mProbed = 0;
  Fdt     = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return FALSE;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mFtpmCompatible, NULL);
  if ((Node < 0) || !FdtHelperIsAvailable (Fdt, Node) ||
      EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &mWindowBase, &mWindowSize)) ||
      (mWindowSize < 0x40) || (mWindowBase + mWindowSize > MAX_UINT32))
  {
    return FALSE;
  }

  Prop = FdtGetProp (Fdt, Node, "arm,smc-id", &Length);
  if ((Prop == NULL) || (Length != sizeof (UINT32))) {
    return FALSE;
  }

  mSmcId = Fdt32ToCpu (*Prop);
  if (!OpteePresent ()) {
    DEBUG ((DEBUG_INFO, "%a: fTPM node present but no OP-TEE\n", __func__));
    return FALSE;
  }

  mCrb    = (volatile FTPM_CRB_CONTROL *)(UINTN)mWindowBase;
  mProbed = 1;
  DEBUG ((DEBUG_INFO, "%a: fTPM CRB at 0x%lx, SMC 0x%x\n", __func__, mWindowBase, mSmcId));
  return TRUE;
}

/* [Address, Address + Size) inside the CRB window, past the control area. */
STATIC
BOOLEAN
InWindow (
  IN UINT64  Address,
  IN UINT32  Size
  )
{
  return (Size != 0) && (Address >= mWindowBase + sizeof (FTPM_CRB_CONTROL)) &&
         (Address + Size <= mWindowBase + mWindowSize) && (Address + Size > Address);
}

/**
  This service enables the sending of commands to the TPM2.

  @param[in]      InputParameterBlockSize  Size of the TPM2 input parameter block.
  @param[in]      InputParameterBlock      Pointer to the TPM2 input parameter block.
  @param[in,out]  OutputParameterBlockSize Size of the TPM2 output parameter block.
  @param[in]      OutputParameterBlock     Pointer to the TPM2 output parameter block.

  @retval EFI_SUCCESS            The command byte stream was successfully sent to the device and a response was successfully received.
  @retval EFI_DEVICE_ERROR       The command was not successfully sent to the device or a response was not successfully received from the device.
  @retval EFI_BUFFER_TOO_SMALL   The output parameter block is too small.
**/
EFI_STATUS
EFIAPI
Tpm2SubmitCommand (
  IN UINT32      InputParameterBlockSize,
  IN UINT8       *InputParameterBlock,
  IN OUT UINT32  *OutputParameterBlockSize,
  IN UINT8       *OutputParameterBlock
  )
{
  ARM_SMC_ARGS  Args;
  UINT64        CommandAddress, ResponseAddress;
  UINT32        CommandSize, ResponseSize, Length;
  UINT8         *Response;

  if (!FtpmProbe ()) {
    return EFI_DEVICE_ERROR;
  }

  CommandAddress  = LShiftU64 (mCrb->CommandAddressHigh, 32) | mCrb->CommandAddressLow;
  CommandSize     = mCrb->CommandSize;
  ResponseAddress = mCrb->ResponseAddress;
  ResponseSize    = mCrb->ResponseSize;
  if (!InWindow (CommandAddress, CommandSize) || !InWindow (ResponseAddress, ResponseSize)) {
    DEBUG ((DEBUG_ERROR, "%a: CRB buffers outside the window (cmd 0x%lx+0x%x rsp 0x%lx+0x%x)\n",
      __func__, CommandAddress, CommandSize, ResponseAddress, ResponseSize));
    return EFI_DEVICE_ERROR;
  }

  if ((InputParameterBlockSize > CommandSize) || (mCrb->Start & CRB_START_INVOKE)) {
    return EFI_DEVICE_ERROR;
  }

  CopyMem ((VOID *)(UINTN)CommandAddress, InputParameterBlock, InputParameterBlockSize);
  MemoryFence ();
  mCrb->Start = CRB_START_INVOKE;
  MemoryFence ();

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = mSmcId;
  ArmCallSmc (&Args);
  MemoryFence ();

  if ((Args.Arg0 != 0) || (mCrb->Start & CRB_START_INVOKE) || (mCrb->Status & CRB_STATUS_ERROR)) {
    DEBUG ((DEBUG_ERROR, "%a: SMC 0x%x returned 0x%lx, start 0x%x status 0x%x\n", __func__, mSmcId,
      (UINT64)Args.Arg0, mCrb->Start, mCrb->Status));
    mCrb->Start = 0;
    return EFI_DEVICE_ERROR;
  }

  Response = (UINT8 *)(UINTN)ResponseAddress;
  if (ResponseSize < sizeof (TPM2_RESPONSE_HEADER)) {
    return EFI_DEVICE_ERROR;
  }

  Length = SwapBytes32 (ReadUnaligned32 ((UINT32 *)(Response + 2)));
  if ((Length < sizeof (TPM2_RESPONSE_HEADER)) || (Length > ResponseSize)) {
    DEBUG ((DEBUG_ERROR, "%a: bad response size 0x%x\n", __func__, Length));
    return EFI_DEVICE_ERROR;
  }

  if (Length > *OutputParameterBlockSize) {
    *OutputParameterBlockSize = Length;
    return EFI_BUFFER_TOO_SMALL;
  }

  CopyMem (OutputParameterBlock, Response, Length);
  *OutputParameterBlockSize = Length;
  return EFI_SUCCESS;
}

/**
  This service requests use TPM2.

  @retval EFI_SUCCESS      Get the control of TPM2 chip.
  @retval EFI_NOT_FOUND    TPM2 not found.
  @retval EFI_DEVICE_ERROR Unexpected device behavior.
**/
EFI_STATUS
EFIAPI
Tpm2RequestUseTpm (
  VOID
  )
{
  STATIC EFI_STATUS  NvStatus = EFI_NOT_STARTED;

  if (!FtpmProbe ()) {
    return EFI_NOT_FOUND;
  }

  //
  // With a raw area in the tree, OP-TEE runs the fTPM with deferred NV
  // (CFG_FTPM_CRB_NV_DEFERRED): CRB commands fail until a supplicant
  // session has created the TA and loaded its NV. Start that session now,
  // before Tcg2Dxe's first command (TPM2_Startup, PCR banks); if it cannot
  // start, report no TPM instead of a TPM whose every command fails.
  //
  if (NvStatus == EFI_NOT_STARTED) {
    NvStatus = OpteeSuppStartFromDt ();
    if (NvStatus == EFI_UNSUPPORTED) {
      DEBUG ((DEBUG_INFO, "%a: no fTPM NV raw area; NV stays in OP-TEE RAM\n", __func__));
    } else if (EFI_ERROR (NvStatus)) {
      DEBUG ((DEBUG_ERROR, "%a: fTPM NV supplicant: %r; no TPM in firmware\n", __func__, NvStatus));
    }
  }

  return (EFI_ERROR (NvStatus) && (NvStatus != EFI_UNSUPPORTED)) ? EFI_NOT_FOUND : EFI_SUCCESS;
}

/**
  This service register TPM2 device. Not used: this library is the device.

  @retval EFI_UNSUPPORTED  Always.
**/
EFI_STATUS
EFIAPI
Tpm2RegisterTpm2DeviceLib (
  IN TPM2_DEVICE_INTERFACE  *Tpm2Device
  )
{
  return EFI_UNSUPPORTED;
}
