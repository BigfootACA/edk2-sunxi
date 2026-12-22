/** @file
  Tcg2PhysicalPresenceLib with no physical presence interface: the platform
  has no setup UI and ACPI TPM0 _DSM answers every PPI request "not
  implemented" (AcpiDtDxe OpteeFtpm.c), so there is never a pending request.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <IndustryStandard/TcgPhysicalPresence.h>
#include <Library/Tcg2PhysicalPresenceLib.h>

VOID
EFIAPI
Tcg2PhysicalPresenceLibProcessRequest (
  IN      TPM2B_AUTH  *PlatformAuth  OPTIONAL
  )
{
}

BOOLEAN
EFIAPI
Tcg2PhysicalPresenceLibNeedUserConfirm (
  VOID
  )
{
  return FALSE;
}

UINT32
EFIAPI
Tcg2PhysicalPresenceLibGetManagementFlags (
  VOID
  )
{
  return 0;
}

UINT32
EFIAPI
Tcg2PhysicalPresenceLibReturnOperationResponseToOsFunction (
  OUT UINT32  *MostRecentRequest,
  OUT UINT32  *Response
  )
{
  *MostRecentRequest = 0;
  *Response          = 0;
  return TCG_PP_RETURN_TPM_OPERATION_RESPONSE_SUCCESS;
}

UINT32
EFIAPI
Tcg2PhysicalPresenceLibSubmitRequestToPreOSFunctionEx (
  IN OUT UINT32  *OperationRequest,
  IN OUT UINT32  *RequestParameter
  )
{
  return TCG_PP_SUBMIT_REQUEST_TO_PREOS_NOT_IMPLEMENTED;
}

UINT32
EFIAPI
Tcg2PhysicalPresenceLibSubmitRequestToPreOSFunction (
  IN UINT32  OperationRequest,
  IN UINT32  RequestParameter
  )
{
  return TCG_PP_SUBMIT_REQUEST_TO_PREOS_NOT_IMPLEMENTED;
}

UINT32
EFIAPI
Tcg2PhysicalPresenceLibGetUserConfirmationStatusFunction (
  IN UINT32  OperationRequest
  )
{
  return TCG_PP_GET_USER_CONFIRMATION_NOT_IMPLEMENTED;
}
