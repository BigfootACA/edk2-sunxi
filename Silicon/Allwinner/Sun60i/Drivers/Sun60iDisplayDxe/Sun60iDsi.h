/** @file
  Allwinner sun60i (A733) MIPI-DSI0 UEFI GOP helper:
  DE 3.5.2 -> TCON-LCD0 (TCON-TOP0) -> DSI0 v1 -> ComboPHY0 (DISPLL).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUN60I_DSI_H_
#define SUN60I_DSI_H_

#include <Uefi.h>
#include <Protocol/DisplayHandoff.h>

typedef struct {
  UINT32    PixelClockHz;
  UINT32    HActive;
  UINT32    HFrontPorch;
  UINT32    HSync;
  UINT32    HBackPorch;
  UINT32    VActive;
  UINT32    VFrontPorch;
  UINT32    VSync;
  UINT32    VBackPorch;
  UINT32    Lanes;
  UINT32    InitSeqBytes;
  UINT8     InitSeq[DISPLAY_HANDOFF_MAX_INIT_SEQ];
} SUN60I_DSI_RESULT;

/**
  Attempt to probe and bring up a MIPI-DSI0 panel (e.g., Tianma TL060FVXS07 /
  Samsung S6D6FT0 1080x2160) on DE 3.5.2 display 0 -> TCON-LCD0 -> DSI0.

  @param[in]  Fdt       Device tree blob.
  @param[in]  DeBase    Mapped DE 3.5.2 MMIO base (0x05000000).
  @param[in]  DcxoMhz   Measured board DCXO frequency in MHz (24 or 26).
  @param[out] FbBase    Allocated reserved WC framebuffer physical base.
  @param[out] FbPages   Allocated framebuffer page count.
  @param[out] Result    Live programmed timing & DSI metadata for GOP/handoff.

  @retval EFI_SUCCESS   DSI0 panel is running and scanning out FbBase.
**/
EFI_STATUS
Sun60iDsiTryBringUp (
  IN  CONST VOID            *Fdt,
  IN  UINTN                 DeBase,
  IN  UINT32                DcxoMhz,
  OUT EFI_PHYSICAL_ADDRESS  *FbBase,
  OUT UINTN                 *FbPages,
  OUT SUN60I_DSI_RESULT     *Result
  );

#endif // SUN60I_DSI_H_
