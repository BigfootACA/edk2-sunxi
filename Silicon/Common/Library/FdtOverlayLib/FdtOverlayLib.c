/** @file
  Thin UEFI wrapper around libfdt's fdt_overlay_apply() (already compiled
  into MdePkg's BaseFdtLib), with atomic rollback protection so a failed
  overlay application never corrupts the live base FDT.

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

EFI_STATUS
EFIAPI
FdtOverlayApply (
  IN OUT VOID        *Fdt,
  IN     CONST VOID  *Dtbo,
  IN     UINTN       DtboSize
  )
{
  VOID    *WorkFdt;
  VOID    *DtboCopy;
  UINT32  FdtSize;
  UINT32  DtboTotalSize;
  UINT32  MergedSize;
  int     Ret;

  if ((Fdt == NULL) || (Dtbo == NULL) || (DtboSize < sizeof (FDT_HEADER))) {
    return EFI_INVALID_PARAMETER;
  }

  if ((FdtCheckHeader (Fdt) != 0) || (FdtCheckHeader (Dtbo) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  FdtSize = FdtTotalSize (Fdt);
  if (FdtSize < sizeof (FDT_HEADER)) {
    return EFI_INVALID_PARAMETER;
  }

  DtboTotalSize = FdtTotalSize (Dtbo);
  if ((DtboTotalSize < sizeof (FDT_HEADER)) || (DtboTotalSize > DtboSize)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // libfdt's fdt_overlay_apply() mutates both fdt and fdto in-place and erases
  // fdt's magic on any error. Work on scratch copies and commit back only on
  // complete success so a failing overlay never damages the live HOB FDT.
  //
  WorkFdt = AllocateCopyPool (FdtSize, Fdt);
  if (WorkFdt == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  DtboCopy = AllocateCopyPool (DtboTotalSize, Dtbo);
  if (DtboCopy == NULL) {
    FreePool (WorkFdt);
    return EFI_OUT_OF_RESOURCES;
  }

  Ret = fdt_overlay_apply (WorkFdt, DtboCopy);
  FreePool (DtboCopy);

  if (Ret == 0) {
    if ((FdtCheckHeader (WorkFdt) != 0) ||
        ((MergedSize = FdtTotalSize (WorkFdt)) < sizeof (FDT_HEADER)) ||
        (MergedSize > FdtSize))
    {
      FreePool (WorkFdt);
      DEBUG ((DEBUG_ERROR, "%a: merged FDT failed post-apply header check\n", __func__));
      return EFI_DEVICE_ERROR;
    }

    CopyMem (Fdt, WorkFdt, MergedSize);
    FreePool (WorkFdt);
    return EFI_SUCCESS;
  }

  FreePool (WorkFdt);
  DEBUG ((DEBUG_ERROR, "%a: fdt_overlay_apply failed: %d (%a)\n", __func__, Ret, fdt_strerror (Ret)));
  switch (-Ret) {
    case FDT_ERR_NOSPACE:
    case FDT_ERR_NOPHANDLES:
      return EFI_OUT_OF_RESOURCES;
    case FDT_ERR_NOTFOUND:
      return EFI_NOT_FOUND;
    case FDT_ERR_BADOVERLAY:
    case FDT_ERR_BADPHANDLE:
    case FDT_ERR_BADVALUE:
    case FDT_ERR_TRUNCATED:
      return EFI_INVALID_PARAMETER;
    default:
      return EFI_DEVICE_ERROR;
  }
}
