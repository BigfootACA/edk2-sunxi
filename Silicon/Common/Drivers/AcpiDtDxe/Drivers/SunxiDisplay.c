/** @file
  Display adapter \_SB.DISP for sunxi_gpu, which takes over the scan-out
  the GOP left running. _HID RADXA800 (DE only) / RADXA801 (DE + PowerVR) /
  RADXA802 (DE + Mali, reserved).

  _STA is 0x0F only when DISPLAY_HANDOFF_PROTOCOL describes a complete,
  valid mode; otherwise Windows keeps BasicDisplay. All _DSD values are
  this boot's, from the display driver; none are defaults.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DisplayHandoff.h>
#include "AcpiDriver.h"
#include "Sunxi.h"

#define DISP_HID_DE       "RADXA800"   /* display engine only */
#define DISP_HID_POWERVR  "RADXA801"   /* + PowerVR (img,gpu) */
#define DISP_HID_MALI     "RADXA802"   /* + ARM Mali-G310 (not handed over by this firmware yet) */
#define DISP_NAME      "DISP"
#define DISP_GPU_COMPATIBLE  "img,gpu"

//
// The pipeline's other blocks, after the display engine (the matched node):
// their first "reg" and every interrupt, in contract order.
//
STATIC CONST CHAR8 *CONST  mDispBlocks[] = {
  "allwinner,tcon-top1",
  "allwinner,tcon-tv",
  "allwinner,sunxi-hdmi",
};

STATIC CONST CHAR8 *CONST  mDispDsiBlocks[] = {
  "allwinner,tcon-top0",
  "allwinner,tcon-lcd",
  "allwinner,dsi0",
  "allwinner,sunxi-dsi-combo-phy0,sun60iw2",
};

/**
  @return The handoff when it describes a takeover-ready 32-bit framebuffer,
          else NULL (with the reason logged).
**/
STATIC
CONST DISPLAY_HANDOFF_PROTOCOL *
DispHandoff (
  VOID
  )
{
  DISPLAY_HANDOFF_PROTOCOL *Handoff;

  if (EFI_ERROR (gBS->LocateProtocol (&gDisplayHandoffProtocolGuid, NULL, (VOID **)&Handoff))) {
    DEBUG ((DEBUG_INFO, "%a: no firmware display handoff\n", __func__));
    return NULL;
  }
  if ((Handoff->Revision < DISPLAY_HANDOFF_REVISION_V1) || (Handoff->BytesPerPixel != 4) || (Handoff->HActive == 0) ||
      (Handoff->VActive == 0) || (Handoff->PixelClockHz == 0) || ((UINT64)Handoff->PitchBytes < (UINT64)Handoff->HActive * 4) ||
      (Handoff->ReservedBytes < (UINT64)Handoff->PitchBytes * Handoff->VActive) ||
      (Handoff->FrameBufferBase == 0) || (Handoff->FrameBufferBase >= BASE_4GB) ||
      (Handoff->ReservedBytes > BASE_4GB - Handoff->FrameBufferBase) ||
      ((Handoff->Flags & ~(UINT32)(DISPLAY_HANDOFF_HSYNC_POSITIVE | DISPLAY_HANDOFF_VSYNC_POSITIVE)) != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: handoff incomplete or out of range (rev %u, %ux%u, pitch %u, 0x%lx + 0x%lx)\n", __func__,
      Handoff->Revision, Handoff->HActive, Handoff->VActive, Handoff->PitchBytes, Handoff->FrameBufferBase,
      Handoff->ReservedBytes));
    return NULL;
  }
  return Handoff;
}

/**
  Memory32Fixed of Node's first "reg" into Memory, its interrupts into
  Interrupts (one descriptor each, appended to Gsivs).
**/
STATIC
EFI_STATUS
DispAddBlock (
  IN     CONST VOID  *Fdt,
  IN     INT32       Node,
  IN OUT AML_BUFFER  *Memory,
  IN OUT UINT32      *Gsivs,
  IN OUT UINTN       *GsivCount,
  IN     UINTN       GsivMax
  )
{
  UINT64 Base, Size;
  UINT32 Gsiv;
  UINTN Index;

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Base > MAX_UINT32)) {
    return EFI_NOT_FOUND;
  }
  if (Size < SIZE_4KB) {
    Size = SIZE_4KB;
  }
  if (Size > MAX_UINT32 - Base) {
    return EFI_NOT_FOUND;
  }
  AmlGenRdMemory32Fixed (Memory, TRUE, (UINT32)Base, (UINT32)Size);
  for (Index = 0; !EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, Index, &Gsiv, NULL)); Index++) {
    if (*GsivCount >= GsivMax) return EFI_BUFFER_TOO_SMALL;
    Gsivs[(*GsivCount)++] = Gsiv;
  }
  return EFI_SUCCESS;
}

STATIC
VOID
DispAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, DsiResources, Extra, Elements, Class;
  CONST VOID *Fdt = Context->Fdt;
  CONST DISPLAY_HANDOFF_PROTOCOL *Handoff;
  UINT32 Gsivs[16], DsiGsivs[8];
  UINTN GsivCount = 0, DsiGsivCount = 0, Count = 0, Block, Irq, Idx;
  INT32 Other;
  BOOLEAN GpuInCrs, DsiInCrs;
  CONST CHAR8 *Hid;
  UINT8 Sta;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only display engine 0 is handed off; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DispAddBlock (Fdt, Node, &Resources, Gsivs, &GsivCount, ARRAY_SIZE (Gsivs)))) {
    DEBUG ((DEBUG_ERROR, "%a: display engine resources cannot be described; not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }
  for (Block = 0; Block < ARRAY_SIZE (mDispBlocks); Block++) {
    Other = AcpiDtFindCompatible (Fdt, mDispBlocks[Block]);
    if ((Other < 0) || EFI_ERROR (DispAddBlock (Fdt, Other, &Resources, Gsivs, &GsivCount, ARRAY_SIZE (Gsivs)))) {
      DEBUG ((DEBUG_ERROR, "%a: %a resources cannot be described; not published\n", __func__, mDispBlocks[Block]));
      AmlBufferFree (&Resources);
      return;
    }
  }
  //
  // One WDDM adapter owns display and GPU (windows-sunxi plan §8): the
  // img,gpu block follows the four display blocks, its window after theirs
  // and its interrupts after theirs. Firmware still never touches the GPU;
  // its power comes from sunxi_pep's GPU lease.
  //
  GpuInCrs = FALSE;
  Other    = AcpiDtFindCompatible (Fdt, DISP_GPU_COMPATIBLE);
  if ((Other >= 0) && !EFI_ERROR (DispAddBlock (Fdt, Other, &Resources, Gsivs, &GsivCount, ARRAY_SIZE (Gsivs)))) {
    GpuInCrs = TRUE;
  } else if (Other >= 0) {
    DEBUG ((DEBUG_WARN, "%a: %a resources cannot be described; GPU not handed over\n", __func__, DISP_GPU_COMPATIBLE));
  }
  Handoff = DispHandoff ();
  Sta     = (Handoff != NULL) ? 0x0F : 0x00;

  DsiInCrs = FALSE;
  if ((Handoff != NULL) && (Handoff->Revision >= DISPLAY_HANDOFF_REVISION) &&
      ((Handoff->Capabilities & DISPLAY_HANDOFF_CAP_DSI) != 0))
  {
    AmlBufferInit (&DsiResources);
    DsiGsivCount = 0;
    DsiInCrs     = TRUE;
    for (Block = 0; Block < ARRAY_SIZE (mDispDsiBlocks); Block++) {
      Other = AcpiDtFindCompatible (Fdt, mDispDsiBlocks[Block]);
      if ((Other < 0) ||
          EFI_ERROR (DispAddBlock (Fdt, Other, &DsiResources, DsiGsivs, &DsiGsivCount, ARRAY_SIZE (DsiGsivs))))
      {
        DEBUG ((DEBUG_WARN, "%a: %a resources cannot be described; DSI not handed over\n", __func__, mDispDsiBlocks[Block]));
        DsiInCrs = FALSE;
        break;
      }
    }

    if (DsiInCrs && (GsivCount + DsiGsivCount <= ARRAY_SIZE (Gsivs))) {
      AmlBufferAppendBuffer (&Resources, &DsiResources);
      for (Irq = 0; Irq < DsiGsivCount; Irq++) {
        Gsivs[GsivCount++] = DsiGsivs[Irq];
      }
    } else if (DsiInCrs) {
      DEBUG ((DEBUG_WARN, "%a: DSI interrupts overflow _CRS IRQ list; DSI not handed over\n", __func__));
      DsiInCrs = FALSE;
    }

    AmlBufferFree (&DsiResources);
  }

  for (Irq = 0; Irq < GsivCount; Irq++) {
    AmlGenRdInterrupt (&Resources, AML_RD_INT_CONSUMER, &Gsivs[Irq], 1);
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,display-gop-handoff", 1);
  if (GpuInCrs) {
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,gpu-handoff", 1);
    SunxiDsdAddString (&Extra, &Count, "sunxi,gpu-type", "powervr");
  }
  if (Handoff != NULL) {
    AmlBufferInit (&Elements);
    AmlGenInteger (&Elements, Handoff->FrameBufferBase);
    AmlGenInteger (&Elements, Handoff->ReservedBytes);
    AmlGenInteger (&Elements, Handoff->PitchBytes);
    AmlGenString (&Elements, "xrgb8888");
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,gop-framebuffer", &Elements, 4);
    AmlBufferFree (&Elements);

    AmlBufferInit (&Elements);
    AmlGenInteger (&Elements, Handoff->PixelClockHz);
    AmlGenInteger (&Elements, Handoff->HActive);
    AmlGenInteger (&Elements, Handoff->HFrontPorch);
    AmlGenInteger (&Elements, Handoff->HSync);
    AmlGenInteger (&Elements, Handoff->HBackPorch);
    AmlGenInteger (&Elements, Handoff->VActive);
    AmlGenInteger (&Elements, Handoff->VFrontPorch);
    AmlGenInteger (&Elements, Handoff->VSync);
    AmlGenInteger (&Elements, Handoff->VBackPorch);
    AmlGenInteger (&Elements, Handoff->Flags);
    AmlGenInteger (&Elements, Handoff->Vic);
    SunxiDsdAddPackage (&Extra, &Count, "sunxi,gop-timing", &Elements, 11);
    AmlBufferFree (&Elements);

    //
    // Optional modeset / DDC grants (acpi-interface.md, "RADXA801 optional
    // modeset and DDC handoff"): only what a revision 2 producer guarantees;
    // absent properties keep the grant off.
    //
    if (Handoff->Revision >= DISPLAY_HANDOFF_REVISION_V2) {
      if (((Handoff->Capabilities & DISPLAY_HANDOFF_CAP_MODESET) != 0) && (Handoff->ReferenceClockHz != 0)) {
        SunxiDsdAddInteger (&Extra, &Count, "sunxi,display-modeset-handoff", 1);
        SunxiDsdAddInteger (&Extra, &Count, "sunxi,display-reference-clock-hz", Handoff->ReferenceClockHz);
      }
      if ((Handoff->Capabilities & DISPLAY_HANDOFF_CAP_DDC) != 0) {
        SunxiDsdAddInteger (&Extra, &Count, "sunxi,display-ddc-handoff", 1);
      }
    }
    if ((Handoff->Revision >= DISPLAY_HANDOFF_REVISION) && DsiInCrs) {
      if (Handoff->OutputKind == DISPLAY_HANDOFF_OUTPUT_DSI) {
        SunxiDsdAddString (&Extra, &Count, "sunxi,gop-output", "dsi");
      }
      SunxiDsdAddInteger (&Extra, &Count, "sunxi,display-dsi-handoff", 1);
      SunxiDsdAddInteger (&Extra, &Count, "sunxi,dsi-lanes", Handoff->DsiLanes);
      SunxiDsdAddString (&Extra, &Count, "sunxi,dsi-format", "rgb888");
      SunxiDsdAddString (
        &Extra,
        &Count,
        "sunxi,dsi-mode",
        (Handoff->DsiMode == DISPLAY_HANDOFF_DSI_MODE_NON_BURST) ? "non-burst" : "burst"
        );

      AmlBufferInit (&Elements);
      AmlGenInteger (&Elements, Handoff->PixelClockHz);
      AmlGenInteger (&Elements, Handoff->HActive);
      AmlGenInteger (&Elements, Handoff->HFrontPorch);
      AmlGenInteger (&Elements, Handoff->HSync);
      AmlGenInteger (&Elements, Handoff->HBackPorch);
      AmlGenInteger (&Elements, Handoff->VActive);
      AmlGenInteger (&Elements, Handoff->VFrontPorch);
      AmlGenInteger (&Elements, Handoff->VSync);
      AmlGenInteger (&Elements, Handoff->VBackPorch);
      AmlGenInteger (&Elements, Handoff->Flags);
      AmlGenInteger (&Elements, Handoff->Vic);
      SunxiDsdAddPackage (&Extra, &Count, "sunxi,dsi-timing", &Elements, 11);
      AmlBufferFree (&Elements);

      if ((Handoff->DsiInitSeqBytes > 0) && (Handoff->DsiInitSeqBytes <= DISPLAY_HANDOFF_MAX_INIT_SEQ)) {
        AmlBufferInit (&Elements);
        for (Idx = 0; Idx < Handoff->DsiInitSeqBytes; Idx++) {
          AmlGenInteger (&Elements, Handoff->DsiInitSeq[Idx]);
        }

        SunxiDsdAddPackage (&Extra, &Count, "sunxi,dsi-init-seq", &Elements, Handoff->DsiInitSeqBytes);
        AmlBufferFree (&Elements);
      }
    }
  }

  //
  // The _HID says what the adapter carries, so sunxi_gpu.inf gives it the
  // right name at install (DXGI and WMI report that name, not one the driver
  // writes later): RADXA801 with the PowerVR handed over, else RADXA800.
  //
  Hid = GpuInCrs ? DISP_HID_POWERVR : DISP_HID_DE;
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", Hid);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenNameInteger (&Device, "_STA", Sta);
  //
  // _CLS 03/00/00 (VGA-compatible display controller): Windows adds the
  // compatible ID ACPI\CLS_0003&SUBCLS_0000, which display.inf matches, so the
  // device runs as Microsoft Basic Display Adapter until sunxi_gpu (exact
  // ACPI\RADXA80x match) is installed, and falls back to it on rollback.
  //
  AmlBufferInit (&Elements);
  AmlGenInteger (&Elements, 0x03);
  AmlGenInteger (&Elements, 0x00);
  AmlGenInteger (&Elements, 0x00);
  AmlBufferInit (&Class);
  AmlGenPackage (&Class, 3, &Elements);
  AmlGenNameBuffer (&Device, "_CLS", &Class);
  AmlBufferFree (&Class);
  AmlBufferFree (&Elements);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, DISP_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, DISP_NAME);
  if (Handoff != NULL) {
    DEBUG ((DEBUG_INFO, "%a: %a is %a, _STA 0x%x: %ux%u %lu Hz VIC %u, fb 0x%lx/0x%lx pitch %u, %u IRQs, GPU %a, rev %u caps 0x%x ref %lu Hz\n",
      __func__, DISP_NAME, Hid, Sta, Handoff->HActive, Handoff->VActive, Handoff->PixelClockHz,
      Handoff->Vic, Handoff->FrameBufferBase, Handoff->ReservedBytes, Handoff->PitchBytes, GsivCount,
      GpuInCrs ? "in _CRS" : "omitted", Handoff->Revision,
      (Handoff->Revision >= DISPLAY_HANDOFF_REVISION_V2) ? Handoff->Capabilities : 0,
      (Handoff->Revision >= DISPLAY_HANDOFF_REVISION_V2) ? Handoff->ReferenceClockHz : 0));
  } else {
    DEBUG ((DEBUG_INFO, "%a: %a is %a, _STA 0 (no handoff)\n", __func__, DISP_NAME, Hid));
  }
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mSunxiDisplayCompatible[] = {
  "allwinner,display-engine-v352",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiDisplay = {
  .Name       = "sunxi display handoff",
  .Compatible = mSunxiDisplayCompatible,
  .Add        = DispAdd
};
