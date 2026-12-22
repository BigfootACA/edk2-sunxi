/** @file
  fTPM in OP-TEE behind a TPM 2.0 CRB, Arm SMC start method: \_SB.TPM0
  (MSFT0101) and TPM2 StartMethod 11, from the firmware-only node
  "edk2-sunxi,optee-ftpm-crb" (reg = CRB window, arm,smc-id).

  Nothing is published unless OP-TEE answers OPTEE_SMC_CALLS_UID: without
  it Windows would see a broken TPM.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AcpiDt.h"
#include "Dsdt.h"
#include <IndustryStandard/Tpm2Acpi.h>
#include <Library/ArmSmcLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/OpteeRawFsArea.h>

#define FTPM_HID   "MSFT0101"
#define FTPM_NAME  "TPM0"
#define RAWFS_COMPATIBLE  "edk2-sunxi,optee-rawfs"

#define OPTEE_SMC_CALLS_UID  0xBF00FF01

STATIC CONST CHAR8 *CONST  mFtpmCompatible[] = {
  "edk2-sunxi,optee-ftpm-crb",
  NULL
};

#pragma pack(1)
typedef struct {
  EFI_TPM2_ACPI_TABLE                                       Table;
  EFI_TPM2_ACPI_START_METHOD_SPECIFIC_PARAMETERS_ARM_SMC    Smc;
} FTPM_TPM2_TABLE;
#pragma pack()

ACPI_VERIFY (sizeof (FTPM_TPM2_TABLE) == 64, FtpmTpm2TableSize);

//
// TCG PC Client Physical Presence Interface 1.3 and the platform reset
// attack mitigation (memory clear) _DSMs. tpm.sys calls them while it
// starts (TpmCallDSMMethod) and fails with STATUS_OBJECT_NAME_NOT_FOUND
// when \_SB.TPM0 has no _DSM. The firmware runs no physical presence
// operations, so every request answers "not implemented" and the status
// queries answer "nothing pending / no previous operation".
//
#define FTPM_PPI_DSM  "3dddfaa6-361b-4eb4-a424-8d10089d1653"
#define FTPM_MOR_DSM  "376054ed-cc13-4675-901c-4756d7f2d45d"

STATIC
VOID
FtpmAddDsm (
  IN OUT AML_BUFFER  *Device
  )
{
  STATIC CONST UINT8  PpiFunctions[] = { 0xFF, 0x01 };     // functions 0-8
  STATIC CONST UINT32 PpiPending[]   = { 0, 0 };           // success, no request
  STATIC CONST UINT32 PpiLast[]      = { 0, 0, 0 };        // success, none, success
  STATIC CONST UINT8  MorFunctions[] = { 0x01 };           // function 0 only: no memory clear
  STATIC CONST AML_DSM_FUNCTION Ppi[] = {
    { .FunctionIndex = 0, .Kind = AmlDsmReturnBuffer,  .Bytes = PpiFunctions, .Size = sizeof (PpiFunctions) },
    { .FunctionIndex = 1, .Kind = AmlDsmReturnString,  .Method = "1.3" },
    { .FunctionIndex = 2, .Kind = AmlDsmReturnInteger, .Value = 1 },   // submit: not implemented
    { .FunctionIndex = 3, .Kind = AmlDsmReturnPackage, .Integers = PpiPending, .IntegerCount = ARRAY_SIZE (PpiPending) },
    { .FunctionIndex = 4, .Kind = AmlDsmReturnInteger, .Value = 0 },   // transition: none
    { .FunctionIndex = 5, .Kind = AmlDsmReturnPackage, .Integers = PpiLast, .IntegerCount = ARRAY_SIZE (PpiLast) },
    { .FunctionIndex = 6, .Kind = AmlDsmReturnInteger, .Value = 3 },   // language: not implemented
    { .FunctionIndex = 7, .Kind = AmlDsmReturnInteger, .Value = 1 },   // submit 2: not implemented
    { .FunctionIndex = 8, .Kind = AmlDsmReturnInteger, .Value = 0 },   // user confirmation: not implemented
  };
  STATIC CONST AML_DSM_FUNCTION Mor[] = {
    { .FunctionIndex = 0, .Kind = AmlDsmReturnBuffer,  .Bytes = MorFunctions, .Size = sizeof (MorFunctions) },
    { .FunctionIndex = 1, .Kind = AmlDsmReturnInteger, .Value = 1 },   // set MOR: general failure
  };
  STATIC CONST AML_DSM_SET Sets[] = {
    { .Uuid = FTPM_PPI_DSM, .Functions = Ppi, .Count = ARRAY_SIZE (Ppi) },
    { .Uuid = FTPM_MOR_DSM, .Functions = Mor, .Count = ARRAY_SIZE (Mor) },
  };

  AmlGenDsmSet (Device, Sets, ARRAY_SIZE (Sets));
}

STATIC
BOOLEAN
OpteePresent (
  VOID
  )
{
  STATIC INTN  Present = -1;
  ARM_SMC_ARGS Args;

  if (Present < 0) {
    ZeroMem (&Args, sizeof (Args));
    Args.Arg0 = OPTEE_SMC_CALLS_UID;
    ArmCallSmc (&Args);
    // 384fb3e0-e7f8-11e3-af63-0002a5d5c51b
    Present = ((UINT32)Args.Arg0 == 0x384FB3E0) && ((UINT32)Args.Arg1 == 0xE7F811E3) &&
              ((UINT32)Args.Arg2 == 0xAF630002) && ((UINT32)Args.Arg3 == 0xA5D5C51B);
    if (!Present) {
      DEBUG ((DEBUG_INFO, "%a: no OP-TEE (UID %x %x %x %x)\n", __func__,
        (UINT32)Args.Arg0, (UINT32)Args.Arg1, (UINT32)Args.Arg2, (UINT32)Args.Arg3));
    }
  }
  return Present > 0;
}

STATIC
EFI_STATUS
FtpmRead (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINT64      *Base,
  OUT UINT64      *Size,
  OUT UINT32      *SmcId
  )
{
  CONST UINT32               *Prop;
  INT32                      Length, RawFsNode;
  OPTEE_RAWFS_AREA_PROTOCOL  *Area;

  if (!FdtHelperIsAvailable (Fdt, Node) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, Base, Size)) ||
      (*Size < 0x40) || (*Base + *Size > MAX_UINT32))
  {
    return EFI_NOT_FOUND;
  }
  Prop = fdt_getprop (Fdt, Node, "arm,smc-id", &Length);
  if (!Prop || (Length != sizeof (UINT32))) {
    return EFI_NOT_FOUND;
  }
  *SmcId = fdt32_to_cpu (*Prop);
  if (!OpteePresent ()) {
    return EFI_UNSUPPORTED;
  }

  //
  // With a rawfs node in the tree, OP-TEE runs the fTPM with deferred NV
  // (CFG_FTPM_CRB_NV_DEFERRED): CRB commands fail until the supplicant
  // mounts the raw area and opens the fTPM TA session. Match
  // Tpm2DeviceLibOpteeCrb and OpteeRawFs: do not publish MSFT0101/TPM2
  // unless the supplicant is running.
  //
  RawFsNode = FdtNodeOffsetByCompatible (Fdt, -1, RAWFS_COMPATIBLE);
  if ((RawFsNode >= 0) && FdtHelperIsAvailable (Fdt, RawFsNode)) {
    if (EFI_ERROR (gBS->LocateProtocol (&gOpteeRawFsAreaProtocolGuid, NULL, (VOID **)&Area)) ||
        (Area->Revision < OPTEE_RAWFS_AREA_REVISION))
    {
      DEBUG ((DEBUG_INFO, "%a: fTPM NV supplicant not running; %a not published\n", __func__, FTPM_NAME));
      return EFI_UNSUPPORTED;
    }
  }

  return EFI_SUCCESS;
}

STATIC
VOID
FtpmAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER   Device, Resources;
  CONST VOID   *Fdt = Context->Fdt;
  UINT64       Base, Size;
  UINT32       SmcId;

  if ((Index != 0) || EFI_ERROR (FtpmRead (Fdt, Node, &Base, &Size, &SmcId))) {
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node))) {
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", FTPM_HID);
  AmlGenNameString8 (&Device, "_CID", FTPM_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  FtpmAddDsm (&Device);
  AmlGenDevice (Scope, FTPM_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, FTPM_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a, CRB 0x%lx/0x%lx, SMC 0x%x\n", __func__,
    FTPM_NAME, FTPM_HID, Base, Size, SmcId));

  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
}

EFI_STATUS
EFIAPI
GenerateTpm2 (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  CONST VOID       *Fdt = Context->Fdt;
  FTPM_TPM2_TABLE  *Tpm2;
  UINT64           Base, Size;
  UINT32           SmcId;
  INT32            Node;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, mFtpmCompatible[0]);
  if ((Node < 0) || EFI_ERROR (FtpmRead (Fdt, Node, &Base, &Size, &SmcId))) {
    return EFI_UNSUPPORTED;
  }

  if (!(Tpm2 = AllocateZeroPool (sizeof (*Tpm2)))) {
    return EFI_OUT_OF_RESOURCES;
  }
  AcpiInitHeader (
    &Tpm2->Table.Header,
    EFI_ACPI_5_0_TRUSTED_COMPUTING_PLATFORM_2_TABLE_SIGNATURE,
    sizeof (*Tpm2),
    EFI_TPM2_ACPI_TABLE_REVISION_4,
    ACPI_CREATOR_ID_INTL
    );
  Tpm2->Table.Flags                = 0;     // PlatformClass 0: client
  Tpm2->Table.AddressOfControlArea = Base;
  Tpm2->Table.StartMethod          = EFI_TPM2_ACPI_TABLE_START_METHOD_COMMAND_RESPONSE_BUFFER_INTERFACE_WITH_SMC;
  Tpm2->Smc.Interrupt              = 0;     // polled
  Tpm2->Smc.Flags                  = 0;
  Tpm2->Smc.OperationFlags         = 0;     // no idle support
  Tpm2->Smc.SmcFunctionId          = SmcId;
  *Table = &Tpm2->Table.Header;
  return EFI_SUCCESS;
}

CONST ACPI_DRIVER  gAcpiDriverOpteeFtpm = {
  .Name       = "OP-TEE fTPM",
  .Compatible = mFtpmCompatible,
  .Add        = FtpmAdd
};
