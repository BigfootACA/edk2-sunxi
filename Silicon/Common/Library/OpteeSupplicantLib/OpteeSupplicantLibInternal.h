/** @file
  Shared between the two files of OpteeSupplicantLib.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef OPTEE_SUPPLICANT_LIB_INTERNAL_H_
#define OPTEE_SUPPLICANT_LIB_INTERNAL_H_

#include <Uefi.h>

/* The static SHM window OpteeSuppStart gave the message client. */
VOID
OpteeSuppGetShm (
  OUT UINT64  *Base,
  OUT UINT64  *Size
  );

/* TRUE: another module started the supplicant; this instance forwards to it. */
BOOLEAN
OpteeSuppFindRemote (
  VOID
  );

#endif
