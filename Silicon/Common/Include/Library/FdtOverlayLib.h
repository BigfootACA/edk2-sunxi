/** @file
  Device tree overlay (.dtbo) application wrapper on top of libfdt.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef FDT_OVERLAY_LIB_H_
#define FDT_OVERLAY_LIB_H_

#include <Uefi/UefiBaseType.h>

/**
  Apply a compiled Device Tree Overlay (.dtbo) onto a writable base FDT
  in-place. The base FDT must have been opened with enough padding (e.g.
  via FdtOpenInto) to absorb the merged nodes, properties, and symbols.
  Application is atomic: on any error the base FDT is left unmodified, and
  the caller's Dtbo buffer is never modified.

  @param[in,out] Fdt       Writable base device tree blob.
  @param[in]     Dtbo      Compiled device tree overlay blob (.dtbo).
  @param[in]     DtboSize  Size of Dtbo in bytes.

  @retval EFI_SUCCESS            Overlay applied cleanly.
  @retval EFI_INVALID_PARAMETER  Fdt or Dtbo is invalid.
  @retval EFI_OUT_OF_RESOURCES   Insufficient pool memory or FDT padding space.
  @retval EFI_NOT_FOUND          An overlay symbol/target was not found in Fdt.
  @retval EFI_DEVICE_ERROR       libfdt rejected the overlay.
**/
EFI_STATUS
EFIAPI
FdtOverlayApply (
  IN OUT VOID        *Fdt,
  IN     CONST VOID  *Dtbo,
  IN     UINTN       DtboSize
  );

#endif // FDT_OVERLAY_LIB_H_
