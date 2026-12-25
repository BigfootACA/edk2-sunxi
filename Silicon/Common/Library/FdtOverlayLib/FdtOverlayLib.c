/** @file
  Thin UEFI wrapper around libfdt's fdt_overlay_apply() (already compiled
  into MdePkg's BaseFdtLib).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/FdtOverlayLib.h>
#include <Library/MemoryAllocationLib.h>

//
// Exported by MdePkg/Library/BaseFdtLib/libfdt/libfdt/fdt_overlay.c and
// fdt_strerror.c, which BaseFdtLib compiles directly.
//
extern int
fdt_overlay_apply (
  void  *fdt,
  void  *fdto
  );

extern const char *
fdt_strerror (
  int  errval
  );

#define LIBFDT_ERR_NOTFOUND    1
#define LIBFDT_ERR_NOSPACE     3
#define LIBFDT_ERR_BADOVERLAY  17

EFI_STATUS
EFIAPI
FdtOverlayApply (
  IN OUT VOID        *Fdt,
  IN     CONST VOID  *Dtbo,
  IN     UINTN       DtboSize
  )
{
  VOID    *DtboCopy;
  UINT32  TotalSize;
  int     Ret;

  if ((Fdt == NULL) || (Dtbo == NULL) || (DtboSize < sizeof (FDT_HEADER))) {
    return EFI_INVALID_PARAMETER;
  }

  if ((FdtCheckHeader (Fdt) != 0) || (FdtCheckHeader (Dtbo) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  TotalSize = FdtTotalSize (Dtbo);
  if ((TotalSize == 0) || (TotalSize > DtboSize)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // fdt_overlay_apply() patches phandles inside fdto in-place before merging;
  // copy to a writable scratch buffer so FV-backed blobs stay intact.
  //
  DtboCopy = AllocateCopyPool (TotalSize, Dtbo);
  if (DtboCopy == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Ret = fdt_overlay_apply (Fdt, DtboCopy);
  FreePool (DtboCopy);

  if (Ret == 0) {
    return EFI_SUCCESS;
  }

  DEBUG ((DEBUG_ERROR, "%a: fdt_overlay_apply failed: %d (%a)\n", __func__, Ret, fdt_strerror (Ret)));
  switch (-Ret) {
    case LIBFDT_ERR_NOSPACE:
      return EFI_OUT_OF_RESOURCES;
    case LIBFDT_ERR_NOTFOUND:
      return EFI_NOT_FOUND;
    case LIBFDT_ERR_BADOVERLAY:
      return EFI_INVALID_PARAMETER;
    default:
      return EFI_DEVICE_ERROR;
  }
}
