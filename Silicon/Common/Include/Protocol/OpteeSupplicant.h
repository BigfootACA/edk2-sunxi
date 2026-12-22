/** @file
  The one UEFI OP-TEE supplicant, shared by every module that links
  OpteeSupplicantLib.

  The library keeps the mounted REE FS raw area and its OP-TEE client in
  module statics. The first module to start it installs this protocol;
  the library instances in other modules find it and forward to it instead
  of mounting the area a second time (two mounts of one area would each
  cache its table and overwrite each other's updates).

  Boot services only: the supplicant needs the block device. After
  ExitBootServices the interface is gone.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef OPTEE_SUPPLICANT_PROTOCOL_H_
#define OPTEE_SUPPLICANT_PROTOCOL_H_

#define OPTEE_SUPPLICANT_PROTOCOL_GUID \
  { 0x6c1f3a2e, 0x8d47, 0x4b9e, { 0x9a, 0x51, 0x0e, 0x7c, 0x2b, 0x64, 0xd3, 0x18 } }

typedef struct _OPTEE_SUPPLICANT_PROTOCOL OPTEE_SUPPLICANT_PROTOCOL;

/**
  One parameter of an OP-TEE open/invoke, as OpteeMsgClient's OMC_USER_PARAM
  (same layout, kept here so callers need not include the portable header).
**/
typedef struct {
  UINT32    Attr;         // OPTEE_SUPP_ATTR_*, 0 = none
  UINT64    A;
  UINT64    B;
  UINT64    C;
  VOID      *Buffer;      // TMEM: copied through the shared window
  UINT64    Size;         // TMEM: in = buffer size, out = size the TEE set
} OPTEE_SUPP_PARAM;

#define OPTEE_SUPP_ATTR_VALUE_INPUT   0x1
#define OPTEE_SUPP_ATTR_VALUE_OUTPUT  0x2
#define OPTEE_SUPP_ATTR_VALUE_INOUT   0x3
#define OPTEE_SUPP_ATTR_TMEM_INPUT    0x9
#define OPTEE_SUPP_ATTR_TMEM_OUTPUT   0xA
#define OPTEE_SUPP_ATTR_TMEM_INOUT    0xB
#define OPTEE_SUPP_MAX_PARAMS         4

/**
  Open a session (login REE kernel, no parameters) on the supplicant's client,
  so the RPCs the TA or PTA makes while it starts (REE FS) are served.

  @retval  TEE result (0 = success); *Origin the TEE origin.
**/
typedef
UINT32
(EFIAPI *OPTEE_SUPP_OPEN_SESSION)(
  IN  CONST UINT8  Uuid[16],
  OUT UINT32       *Session,
  OUT UINT32       *Origin
  );

/**
  Invoke Func on Session through the supplicant's client (RPCs served).

  @retval  TEE result (0 = success).
**/
typedef
UINT32
(EFIAPI *OPTEE_SUPP_INVOKE)(
  IN     UINT32            Session,
  IN     UINT32            Func,
  IN OUT OPTEE_SUPP_PARAM  *Params,
  IN     UINT32            Count,
  OUT    UINT32            *Origin
  );

/**
  Also invoke Func (no parameters) on Session whenever the supplicant flushes:
  OpteeSuppFlush and ReadyToBoot. For sessions that only mark their data
  dirty (StMM variables, fTPM NV) and write it back on request.

  @retval EFI_SUCCESS           Registered.
  @retval EFI_OUT_OF_RESOURCES  Too many registered.
**/
typedef
EFI_STATUS
(EFIAPI *OPTEE_SUPP_ADD_FLUSH)(
  IN UINT32  Session,
  IN UINT32  Func
  );

/** Write everything dirty back (fTPM NV and the registered sessions). **/
typedef
EFI_STATUS
(EFIAPI *OPTEE_SUPP_FLUSH)(
  VOID
  );

struct _OPTEE_SUPPLICANT_PROTOCOL {
  OPTEE_SUPP_OPEN_SESSION    OpenSession;
  OPTEE_SUPP_INVOKE          Invoke;
  OPTEE_SUPP_ADD_FLUSH       AddFlush;
  OPTEE_SUPP_FLUSH           Flush;
};

extern EFI_GUID  gOpteeSupplicantProtocolGuid;

#endif
