/** @file
  sun60i (A733) HDMI GOP: DE 3.5.2 -> TCON_TV0 (TCON-TOP1) -> DW HDMI TX.
  TCON_TV0's pixel clock comes from the HDMI PHY PLL, so the PLL starts
  last. One mode, 1080p60 (720p60 if the EDID lacks 1080p), XRGB8888.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/DwHdmiLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/DisplayHandoff.h>

#include "Sun60iDsi.h"

//
// SoC constants not described by the vendor device tree.
//
#define SUN60I_FB_RESERVE_BYTES SIZE_64MB   // GOP framebuffer + OS scanout VRAM

#define SYSCFG_BASE             0x03000000
#define   SYSCFG_RESCAL_CTRL      0x160
#define   SYSCFG_RES1_CTRL        0x164
#define RTC_XO_CTRL             0x07090160  // [15:14] DCXO: 0 24 MHz, 1 19.2 MHz, 2 26 MHz
#define HDMI_PHY_WRAPPER        0xE0000     // from the HDMI base
#define HDMI_PHY_I2C_ADDRESS    0x69
#define HDMI_SFR_KHZ            24000

//
// HDMI PHY wrapper (pixel / TMDS clock PLL)
//
#define WRAP_CTRL               0x00        // phy_reset, pddq, txpwron, enhpdrxsense
#define WRAP_PLL                0x20
#define   PLL_EN                  BIT31
#define   PLL_LDO_EN              BIT30
#define   PLL_LOCK_EN             BIT29
#define   PLL_OUTPUT_GATE         BIT27
#define   PLL_FIELDS              (0x7FU << 16 | 0xFFU << 8 | BIT7 | BIT6 | BIT5 | BIT1)
#define WRAP_CLK                0x24
#define   CLK_LEVEL_SHIFTER       BIT7
#define   CLK_OUTCLK_CCU          BIT8
#define WRAP_PLL_SDM0           0x28
#define WRAP_PLL_SDM1           0x2C
#define WRAP_PLL_SDM2           0x30
#define WRAP_PLL_STATUS         0x40
#define   PLL_LOCKED              BIT0

//
// Display engine 3.5.2, display 0
//
#define DE_RESET                0x8000
#define DE_CLK                  0x8004
#define DE_MBUS                 0x8008
#define DE_TCON_MUX             0x8010
#define DE_UCH2CORE             0x802C
#define DE_PORT2CHN0            0x8030
#define DE_BUF_DEPTH0           0x8050
#define DE_RTMX0_CTL            0x8100
#define DE_RTMX0_SIZE           0x8108
#define DE_UI0_OVL              0x1C1000    // channel 6 (UI 0), overlay registers
#define DE_BLD0                 0x281000    // display 0 blender
#define DE_TCON_TV0             4           // DE2TCON mux value of TCON_TV0 (DT endpoint reg)
#define DE_PORT_UI0             8           // port to channel: 8 + UI id
#define DE_FMT_XRGB8888         0x04

//
// TCON-TOP1 and TCON_TV0
//
#define TOP_CLK_SRC             0x00        // b3: TV0 clock from CCU (1) / HDMI PHY (0); b1: eDP (1) / HDMI (0)
#define TOP_GATE                0x20
#define   TOP_TV0_GATES           (BIT28 | BIT20)
#define TV_GCTL                 0x00
#define TV_INT                  0x04
#define TV_SRC                  0x40
#define TV_IO_POL               0x88
#define TV_IO_TRI               0x8C
#define TV_CTL                  0x90
#define   TV_EN                   BIT31
#define   TV_START_DELAY          (31U << 4)
#define TV_BASIC1               0x98
#define TV_BASIC2               0x9C
#define TV_BASIC3               0xA0
#define TV_BASIC4               0xA4
#define TV_BASIC5               0xA8
#define TV_DATA_POL0            0x330
#define TV_DATA_POL1            0x334
#define TV_DATA_TRI0            0x338
#define TV_DATA_TRI1            0x33C
#define TV_PIXEL_FMT            0x340

typedef struct {
  DW_HDMI_MODE             Mode;
  UINT32                   PllN;        // 24 MHz DCXO
  UINT32                   PllP;
  CONST DW_HDMI_PHY_REG    *Phy;
} SUN60I_MODE;

//
// Synopsys PHY: MPLL (0x06, 0x10, 0x11) for 8 bit colour, then the board's
// drive row for TMDS < 185.625 MHz (DT "snps_phy" row 0).
//
STATIC CONST DW_HDMI_PHY_REG  mPhy148[] = {
  { 0x06, 0x0001 }, { 0x10, 0x2080 }, { 0x11, 0x020A }, { 0x19, 0x0007 }, { 0x0E, 0x8160 }, { 0x09, 0x8188 }
};
STATIC CONST DW_HDMI_PHY_REG  mPhy74[] = {
  { 0x06, 0x0002 }, { 0x10, 0x1142 }, { 0x11, 0x0214 }, { 0x19, 0x0007 }, { 0x0E, 0x8160 }, { 0x09, 0x8188 }
};

STATIC CONST SUN60I_MODE  mModes[] = {
  { { 148500, 1920, 88, 44, 148, 1080, 4, 5, 36, TRUE, TRUE, 16 }, 0x62, 0x0F, mPhy148 },
  { { 74250, 1280, 110, 40, 220, 720, 5, 5, 20, TRUE, TRUE, 4 }, 0x62, 0x1F, mPhy74 },
};

typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} DISPLAY_DEVICE_PATH;

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL            Gop;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE       GopMode;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION    Info;
  FRAME_BUFFER_CONFIGURE                  *Blt;
  DISPLAY_HANDOFF_PROTOCOL                Handoff;
  DISPLAY_DEVICE_PATH                     DevicePath;
  UINTN                                   De;
  UINTN                                   Top;
  UINTN                                   Tv;
  UINTN                                   Hdmi;
} SUN60I_DISPLAY;

#define DISPLAY_FROM_GOP(a)  BASE_CR (a, SUN60I_DISPLAY, Gop)

STATIC
EFI_STATUS
EFIAPI
GopQueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  **Info
  )
{
  if ((ModeNumber != 0) || (SizeOfInfo == NULL) || (Info == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Info = AllocateCopyPool (sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION), This->Mode->Info);
  if (*Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *SizeOfInfo = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
GopSetMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *This,
  IN UINT32                        ModeNumber
  )
{
  return (ModeNumber == 0) ? EFI_SUCCESS : EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
EFIAPI
GopBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL      *BltBuffer OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta OPTIONAL
  )
{
  return FrameBufferBlt (
           DISPLAY_FROM_GOP (This)->Blt,
           BltBuffer,
           BltOperation,
           SourceX,
           SourceY,
           DestinationX,
           DestinationY,
           Width,
           Height,
           Delta
           );
}

/**
  @return 24 or 26 (MHz), 0 if unsupported.
**/
STATIC
UINT32
DcxoMhz (
  VOID
  )
{
  switch ((MmioRead32 (RTC_XO_CTRL) >> 14) & 3) {
    case 0:
    case 3:
      return 24;
    case 2:
      return 26;
    default:
      return 0;
  }
}

/**
  Does EDID block 0 offer Width x Height at about RefreshHz (established
  timings are not checked: 1080p / 720p only appear in DTDs or the CEA
  extension; the first DTD is the preferred mode)?
**/
STATIC
BOOLEAN
EdidHasMode (
  IN CONST UINT8  *Edid,
  IN UINTN        Width,
  IN UINTN        Height
  )
{
  UINTN        Index;
  CONST UINT8  *Dtd;

  for (Index = 0; Index < 4; Index++) {
    Dtd = Edid + 0x36 + Index * 18;
    if ((Dtd[0] == 0) && (Dtd[1] == 0)) {
      continue;                             // display descriptor
    }

    if (((Dtd[2] | ((Dtd[4] & 0xF0) << 4)) == Width) && ((Dtd[5] | ((Dtd[7] & 0xF0) << 4)) == Height)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
CONST SUN60I_MODE *
PickMode (
  IN SUN60I_DISPLAY  *Display
  )
{
  UINT8       Edid[128];
  UINTN       Ms;
  EFI_STATUS  Status;

  for (Ms = 0; (Ms < 1000) && !DwHdmiHotPlug (Display->Hdmi); Ms += 10) {
    MicroSecondDelay (10 * 1000);
  }

  if (!DwHdmiHotPlug (Display->Hdmi)) {
    DEBUG ((DEBUG_INFO, "Sun60iDisplay: no sink (hot plug low), 1080p60 anyway\n"));
    return &mModes[0];
  }

  MicroSecondDelay (100 * 1000);
  Status = DwHdmiReadEdid (Display->Hdmi, 0, Edid);
  if (EFI_ERROR (Status) || (Edid[0] != 0x00) || (Edid[1] != 0xFF) || (Edid[7] != 0x00)) {
    DEBUG ((DEBUG_INFO, "Sun60iDisplay: EDID: %r, 1080p60\n", Status));
    return &mModes[0];
  }

  DEBUG ((DEBUG_INFO, "Sun60iDisplay: EDID %c%c%c %02x%02x, preferred %ux%u, %u extension(s)\n",
    '@' + ((Edid[8] >> 2) & 0x1F), '@' + (((Edid[8] & 3) << 3) | (Edid[9] >> 5)), '@' + (Edid[9] & 0x1F),
    Edid[11], Edid[10], Edid[0x38] | ((Edid[0x3A] & 0xF0) << 4), Edid[0x3B] | ((Edid[0x3D] & 0xF0) << 4), Edid[0x7E]));
  if (!EdidHasMode (Edid, 1920, 1080) && EdidHasMode (Edid, 1280, 720)) {
    return &mModes[1];
  }

  return &mModes[0];
}

STATIC
VOID
SetupDisplayEngine (
  IN SUN60I_DISPLAY        *Display,
  IN CONST DW_HDMI_MODE    *Mode,
  IN EFI_PHYSICAL_ADDRESS  Fb
  )
{
  UINTN   De;
  UINTN   Ovl;
  UINTN   Bld;
  UINT32  Size;

  De   = Display->De;
  Ovl  = De + DE_UI0_OVL;
  Bld  = De + DE_BLD0;
  Size = ((UINT32)(Mode->VActive - 1) << 16) | (Mode->HActive - 1);

  MmioOr32 (De + DE_RESET, BIT0);
  MmioOr32 (De + DE_CLK, BIT0);
  MmioOr32 (De + DE_MBUS, BIT4 | BIT0);
  MmioWrite32 (De + DE_TCON_MUX, (MmioRead32 (De + DE_TCON_MUX) & ~0xFU) | DE_TCON_TV0);
  MmioAnd32 (De + DE_UCH2CORE, ~0xFU);                       // UI 0 -> display 0
  MmioWrite32 (De + DE_PORT2CHN0, (MmioRead32 (De + DE_PORT2CHN0) & ~0xF00U) | (DE_PORT_UI0 << 8));
  MmioWrite32 (De + DE_BUF_DEPTH0, 0x2000);
  MmioWrite32 (De + DE_RTMX0_CTL, BIT0);
  MmioWrite32 (De + DE_RTMX0_SIZE, Size);

  //
  // UI 0, layer 0: the framebuffer, no scaling.
  //
  MmioWrite32 (Ovl + 0x04, Size);
  MmioWrite32 (Ovl + 0x08, 0);
  MmioWrite32 (Ovl + 0x0C, Mode->HActive * 4);
  MmioWrite32 (Ovl + 0x10, (UINT32)Fb);
  MmioWrite32 (Ovl + 0x14, 0);
  MmioWrite32 (Ovl + 0x80, (UINT32)RShiftU64 (Fb, 32) & 0xFF);
  MmioWrite32 (Ovl + 0x84, 0);
  MmioWrite32 (Ovl + 0x88, Size);
  MmioWrite32 (Ovl + 0xF0, 0);
  MmioWrite32 (Ovl + 0xF8, 0);
  MmioWrite32 (Ovl + 0x20, 0);
  MmioWrite32 (Ovl + 0x40, 0);
  MmioWrite32 (Ovl + 0x60, 0);
  MmioWrite32 (Ovl + 0x00, 0xFF000000 | (DE_FMT_XRGB8888 << 8) | (1 << 1) | BIT0);   // global alpha 0xFF

  //
  // Blender 0: pipe 0 <- port 2 (UI 0), source over black.
  //
  MmioWrite32 (Bld + 0x04, 0xFF000000);
  MmioWrite32 (Bld + 0x08, Size);
  MmioWrite32 (Bld + 0x0C, 0);
  MmioWrite32 (Bld + 0x80, 2);
  MmioWrite32 (Bld + 0x84, 0);
  MmioWrite32 (Bld + 0x88, 0);
  MmioWrite32 (Bld + 0x8C, Size);
  MmioWrite32 (Bld + 0x90, 0x03010301);
  MmioWrite32 (Bld + 0xFC, 0);
  MmioWrite32 (Bld + 0x00, BIT8 | BIT0);
}

STATIC
VOID
SetupTcon (
  IN SUN60I_DISPLAY      *Display,
  IN CONST DW_HDMI_MODE  *Mode
  )
{
  UINTN   Tv;
  UINT32  HTotal;
  UINT32  VTotal;

  Tv     = Display->Tv;
  HTotal = Mode->HActive + Mode->HFrontPorch + Mode->HSync + Mode->HBackPorch;
  VTotal = Mode->VActive + Mode->VFrontPorch + Mode->VSync + Mode->VBackPorch;

  MmioAnd32 (Display->Top + TOP_CLK_SRC, ~(UINT32)(BIT3 | BIT1));   // HDMI, pixel clock from the HDMI PHY PLL
  MmioOr32 (Display->Top + TOP_GATE, TOP_TV0_GATES);

  MmioWrite32 (Tv + TV_CTL, 0);
  MmioWrite32 (Tv + TV_GCTL, 0);
  MmioWrite32 (Tv + TV_INT, 0);
  MmioWrite32 (Tv + TV_GCTL, BIT31);
  MmioWrite32 (Tv + TV_DATA_POL0, 0);
  MmioWrite32 (Tv + TV_DATA_POL1, 0);
  MmioWrite32 (Tv + TV_DATA_TRI0, 0);
  MmioWrite32 (Tv + TV_DATA_TRI1, 0);
  MmioWrite32 (Tv + TV_PIXEL_FMT, 0);
  MmioWrite32 (Tv + TV_BASIC1, VTotal * 2);
  MmioWrite32 (Tv + TV_BASIC2, ((UINT32)(Mode->HActive - 1) << 16) | (Mode->VActive - 1));
  MmioWrite32 (Tv + TV_BASIC3, ((HTotal - 1) << 16) | (Mode->HSync + Mode->HBackPorch - 1));
  MmioWrite32 (Tv + TV_BASIC4, ((VTotal * 2) << 16) | (Mode->VSync + Mode->VBackPorch - 1));
  MmioWrite32 (Tv + TV_BASIC5, ((UINT32)(Mode->HSync - 1) << 16) | (Mode->VSync - 1));
  MmioWrite32 (Tv + TV_IO_POL, BIT26 | (Mode->HSyncPositive ? BIT25 : 0) | (Mode->VSyncPositive ? BIT24 : 0));
  MmioWrite32 (Tv + TV_IO_TRI, 0x0FFFFFFF);
  MmioWrite32 (Tv + TV_SRC, 0);                               // from the DE
  MmioWrite32 (Tv + TV_CTL, TV_START_DELAY);
  MmioWrite32 (Tv + TV_CTL, TV_EN | TV_START_DELAY);
}

/**
  Wrapper PLL -> TMDS / pixel clock, scaled for the DCXO (the table is for
  24 MHz: N' = round ((N + 1) * 24 / Mhz) - 1).
**/
STATIC
EFI_STATUS
StartPll (
  IN SUN60I_DISPLAY     *Display,
  IN CONST SUN60I_MODE  *Mode,
  IN UINT32             Mhz
  )
{
  UINTN   Wrap;
  UINT32  N;
  UINTN   Us;

  Wrap = Display->Hdmi + HDMI_PHY_WRAPPER;
  N    = ((Mode->PllN + 1) * 24 + Mhz / 2) / Mhz - 1;
  MmioAnd32 (Wrap + WRAP_PLL, ~(UINT32)PLL_OUTPUT_GATE);
  MmioWrite32 (Wrap + WRAP_PLL, (MmioRead32 (Wrap + WRAP_PLL) & ~(UINT32)PLL_FIELDS) | (Mode->PllP << 16) | (N << 8));
  MmioWrite32 (Wrap + WRAP_PLL_SDM0, 0x00035000);
  MmioWrite32 (Wrap + WRAP_PLL_SDM1, 0x80000000);
  MmioWrite32 (Wrap + WRAP_PLL_SDM2, 0x30000000);
  MmioOr32 (Wrap + WRAP_PLL, PLL_EN);
  MmioOr32 (Wrap + WRAP_PLL, PLL_LDO_EN);
  MmioOr32 (Wrap + WRAP_CLK, CLK_LEVEL_SHIFTER);
  MmioOr32 (Wrap + WRAP_PLL, PLL_LOCK_EN);
  for (Us = 0; (MmioRead32 (Wrap + WRAP_PLL_STATUS) & PLL_LOCKED) == 0; Us += 10) {
    if (Us >= 20 * 1000) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (10);
  }

  MicroSecondDelay (20);
  MmioOr32 (Wrap + WRAP_PLL, PLL_OUTPUT_GATE);
  DEBUG ((DEBUG_INFO, "Sun60iDisplay: PLL 0x%08x (DCXO %u MHz)\n", MmioRead32 (Wrap + WRAP_PLL), Mhz));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EnableNode (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Compatible,
  OUT UINTN       *Base
  )
{
  CONST CHAR8 *CONST  List[] = { Compatible, NULL };
  INT32               Node;
  UINT64              Reg;
  EFI_STATUS          Status;

  Node = FdtHelperFindCompatible (Fdt, -1, List, NULL);
  if ((Node < 0) || EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Reg, NULL))) {
    DEBUG ((DEBUG_ERROR, "Sun60iDisplay: %a: no node (%d) or no reg\n", Compatible, Node));
    return EFI_NOT_FOUND;
  }

  *Base  = (UINTN)Reg;
  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDisplay: %a: %r\n", Compatible, Status));
  }

  return Status;
}

STATIC
VOID
EFIAPI
HdmiReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUN60I_DISPLAY        *Display;
  CONST SUN60I_MODE     *Mode;
  UINT32                Mhz;
  UINTN                 Pages;
  UINTN                 BltSize;
  VOID                  *Fb;
  EFI_PHYSICAL_ADDRESS  FbBase;
  EFI_HANDLE            Handle;
  EFI_STATUS            Status;

  Display = AllocateZeroPool (sizeof (*Display));
  Mhz     = DcxoMhz ();
  DEBUG ((DEBUG_INFO, "Sun60iDisplay: DCXO %u MHz\n", Mhz));
  if ((Display == NULL) || (Mhz == 0)) {
    return;
  }

  Status = EnableNode (Fdt, "allwinner,display-engine-v352", &Display->De);
  if (!EFI_ERROR (Status)) {
    Status = EnableNode (Fdt, "allwinner,tcon-top1", &Display->Top);
  }

  if (!EFI_ERROR (Status)) {
    Status = EnableNode (Fdt, "allwinner,tcon-tv", &Display->Tv);
  }

  if (!EFI_ERROR (Status)) {
    Status = EnableNode (Fdt, "allwinner,sunxi-hdmi", &Display->Hdmi);
  }

  if (EFI_ERROR (Status)) {
    FreePool (Display);
    return;
  }

  //
  // TCON-TOP routes the TV0 / HDMI clocks before the HDMI core is touched
  // (vendor sunxi_tcon_hdmi_open + sunxi_tcon_hdmi_src): HDMI selected,
  // pixel clock from the HDMI PHY PLL, TV0 clock gate and HDMI source on.
  // Without them every DW-HDMI core register access stalls the bus.
  //
  MmioAnd32 (Display->Top + TOP_CLK_SRC, ~(UINT32)(BIT3 | BIT1));
  MmioOr32 (Display->Top + TOP_GATE, TOP_TV0_GATES);

  //
  // Board resistor for the HDMI PHY ("hdmi_resistor_select" = 1), core
  // init, then wrapper power and sense, PLL output off, PHY PLL as pixel
  // clock (vendor sunxi_hdmi_init order).
  //
  MmioOr32 (SYSCFG_BASE + SYSCFG_RESCAL_CTRL, BIT12);
  MmioAnd32 (SYSCFG_BASE + SYSCFG_RES1_CTRL, ~0xFF000000U);
  DwHdmiInit (Display->Hdmi, HDMI_SFR_KHZ);
  MmioOr32 (Display->Hdmi + HDMI_PHY_WRAPPER + WRAP_CTRL, 0x17);
  MmioAnd32 (Display->Hdmi + HDMI_PHY_WRAPPER + WRAP_PLL, ~(UINT32)PLL_OUTPUT_GATE);
  MmioAnd32 (Display->Hdmi + HDMI_PHY_WRAPPER + WRAP_CLK, ~(UINT32)CLK_OUTCLK_CCU);
  //
  // Give a slow HDMI monitor up to 1 second to assert HPD before probing DSI0.
  //
  {
    BOOLEAN  HdmiPlugged = FALSE;
    for (UINTN WaitMs = 0; WaitMs < 1000; WaitMs += 20) {
      if (DwHdmiHotPlug (Display->Hdmi)) {
        HdmiPlugged = TRUE;
        break;
      }

      MicroSecondDelay (20 * 1000);
    }

    DEBUG ((DEBUG_INFO, "Sun60iDisplay: HPD %u\n", HdmiPlugged));
    if (HdmiPlugged) {
      goto UseHdmi;
    }
  }

  {
    SUN60I_DSI_RESULT  DsiRes;

    Status = Sun60iDsiTryBringUp (Fdt, Display->De, Mhz, &FbBase, &Pages, &DsiRes);
    if (!EFI_ERROR (Status)) {
      Fb = (VOID *)(UINTN)FbBase;

      Display->Info.Version              = 0;
      Display->Info.HorizontalResolution = DsiRes.HActive;
      Display->Info.VerticalResolution   = DsiRes.VActive;
      Display->Info.PixelFormat          = PixelBlueGreenRedReserved8BitPerColor;
      Display->Info.PixelsPerScanLine    = DsiRes.HActive;
      Display->GopMode.MaxMode           = 1;
      Display->GopMode.Mode              = 0;
      Display->GopMode.Info              = &Display->Info;
      Display->GopMode.SizeOfInfo        = sizeof (Display->Info);
      Display->GopMode.FrameBufferBase   = (UINTN)Fb;
      Display->GopMode.FrameBufferSize   = (UINTN)DsiRes.HActive * DsiRes.VActive * 4;
      Display->Gop.QueryMode             = GopQueryMode;
      Display->Gop.SetMode               = GopSetMode;
      Display->Gop.Blt                   = GopBlt;
      Display->Gop.Mode                  = &Display->GopMode;

      BltSize = 0;
      FrameBufferBltConfigure (Fb, &Display->Info, NULL, &BltSize);
      Display->Blt = AllocatePool (BltSize);
      if ((Display->Blt == NULL) || EFI_ERROR (FrameBufferBltConfigure (Fb, &Display->Info, Display->Blt, &BltSize))) {
        return;
      }

      Display->Handoff.Revision         = DISPLAY_HANDOFF_REVISION;
      Display->Handoff.FrameBufferBase  = FbBase;
      Display->Handoff.ReservedBytes    = EFI_PAGES_TO_SIZE (Pages);
      Display->Handoff.PitchBytes       = DsiRes.HActive * 4;
      Display->Handoff.BytesPerPixel    = 4;
      Display->Handoff.PixelClockHz     = DsiRes.PixelClockHz;
      Display->Handoff.HActive          = DsiRes.HActive;
      Display->Handoff.HFrontPorch      = DsiRes.HFrontPorch;
      Display->Handoff.HSync            = DsiRes.HSync;
      Display->Handoff.HBackPorch       = DsiRes.HBackPorch;
      Display->Handoff.VActive          = DsiRes.VActive;
      Display->Handoff.VFrontPorch      = DsiRes.VFrontPorch;
      Display->Handoff.VSync            = DsiRes.VSync;
      Display->Handoff.VBackPorch       = DsiRes.VBackPorch;
      Display->Handoff.Flags            = 0;
      Display->Handoff.Vic              = 0;
      Display->Handoff.ReferenceClockHz = (UINT64)Mhz * 1000000;
      Display->Handoff.Capabilities     = DISPLAY_HANDOFF_CAP_MODESET | DISPLAY_HANDOFF_CAP_DDC | DISPLAY_HANDOFF_CAP_DSI;
      Display->Handoff.OutputKind       = DISPLAY_HANDOFF_OUTPUT_DSI;
      Display->Handoff.DsiLanes         = DsiRes.Lanes;
      Display->Handoff.DsiFormat        = DISPLAY_HANDOFF_DSI_FMT_RGB888;
      Display->Handoff.DsiMode          = DISPLAY_HANDOFF_DSI_MODE_NON_BURST;
      Display->Handoff.DsiInitSeqBytes  = DsiRes.InitSeqBytes;
      CopyMem (Display->Handoff.DsiInitSeq, DsiRes.InitSeq, DsiRes.InitSeqBytes);

      Display->DevicePath.Vendor.Header.Type    = HARDWARE_DEVICE_PATH;
      Display->DevicePath.Vendor.Header.SubType = HW_VENDOR_DP;
      SetDevicePathNodeLength (&Display->DevicePath.Vendor, sizeof (Display->DevicePath.Vendor));
      CopyGuid (&Display->DevicePath.Vendor.Guid, &gEfiCallerIdGuid);
      SetDevicePathEndNode (&Display->DevicePath.End);

      Handle = NULL;
      Status = gBS->InstallMultipleProtocolInterfaces (
                      &Handle,
                      &gEfiGraphicsOutputProtocolGuid,
                      &Display->Gop,
                      &gEfiDevicePathProtocolGuid,
                      &Display->DevicePath,
                      &gDisplayHandoffProtocolGuid,
                      &Display->Handoff,
                      NULL
                      );
      DEBUG ((DEBUG_INFO, "Sun60iDisplay: DSI0 %ux%u, framebuffer 0x%lx: %r\n", DsiRes.HActive, DsiRes.VActive,
        (UINT64)(UINTN)Fb, Status));
      return;
    }
  }

UseHdmi:
  Mode = PickMode (Display);

  //
  // Framebuffer: reserved (scan-out continues after ExitBootServices),
  // below 4 GiB, write-combining. SUN60I_FB_RESERVE_BYTES if available,
  // else one frame; sunxi_gpu uses the whole reservation as scan-out VRAM.
  //
  Pages  = MAX (EFI_SIZE_TO_PAGES ((UINTN)Mode->Mode.HActive * Mode->Mode.VActive * 4),
                EFI_SIZE_TO_PAGES (SUN60I_FB_RESERVE_BYTES));
  FbBase = MAX_UINT32;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, Pages, &FbBase);
  if (EFI_ERROR (Status)) {
    Pages  = EFI_SIZE_TO_PAGES ((UINTN)Mode->Mode.HActive * Mode->Mode.VActive * 4);
    FbBase = MAX_UINT32;
    Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, Pages, &FbBase);
  }
  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (FbBase, EFI_PAGES_TO_SIZE (Pages), EFI_MEMORY_WC);
    if (EFI_ERROR (Status)) {
      gBS->FreePages (FbBase, Pages);
    }
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDisplay: framebuffer (%u pages): %r\n", Pages, Status));
    FreePool (Display);
    return;
  }

  Fb = (VOID *)(UINTN)FbBase;
  ZeroMem (Fb, EFI_PAGES_TO_SIZE (Pages));
  SetupDisplayEngine (Display, &Mode->Mode, (UINTN)Fb);
  SetupTcon (Display, &Mode->Mode);
  DwHdmiSetMode (Display->Hdmi, &Mode->Mode, TRUE);
  Status = StartPll (Display, Mode, Mhz);
  if (!EFI_ERROR (Status)) {
    Status = DwHdmiPhyPowerOn (Display->Hdmi, HDMI_PHY_I2C_ADDRESS, Mode->Phy, 6);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDisplay: HDMI %ux%u: %r\n", Mode->Mode.HActive, Mode->Mode.VActive, Status));
    return;
  }

  MicroSecondDelay (50 * 1000);
  DwHdmiSetAvMute (Display->Hdmi, FALSE);

  Display->Info.Version              = 0;
  Display->Info.HorizontalResolution = Mode->Mode.HActive;
  Display->Info.VerticalResolution   = Mode->Mode.VActive;
  Display->Info.PixelFormat          = PixelBlueGreenRedReserved8BitPerColor;
  Display->Info.PixelsPerScanLine    = Mode->Mode.HActive;
  Display->GopMode.MaxMode           = 1;
  Display->GopMode.Mode              = 0;
  Display->GopMode.Info              = &Display->Info;
  Display->GopMode.SizeOfInfo        = sizeof (Display->Info);
  Display->GopMode.FrameBufferBase   = (UINTN)Fb;
  Display->GopMode.FrameBufferSize   = (UINTN)Mode->Mode.HActive * Mode->Mode.VActive * 4;
  Display->Gop.QueryMode             = GopQueryMode;
  Display->Gop.SetMode               = GopSetMode;
  Display->Gop.Blt                   = GopBlt;
  Display->Gop.Mode                  = &Display->GopMode;

  BltSize = 0;
  FrameBufferBltConfigure (Fb, &Display->Info, NULL, &BltSize);
  Display->Blt = AllocatePool (BltSize);
  if ((Display->Blt == NULL) || EFI_ERROR (FrameBufferBltConfigure (Fb, &Display->Info, Display->Blt, &BltSize))) {
    return;
  }

  //
  // What an OS display driver needs to take the running scan-out over.
  //
  Display->Handoff.Revision        = DISPLAY_HANDOFF_REVISION;
  Display->Handoff.FrameBufferBase = FbBase;
  Display->Handoff.ReservedBytes   = EFI_PAGES_TO_SIZE (Pages);
  Display->Handoff.PitchBytes      = Mode->Mode.HActive * 4;
  Display->Handoff.BytesPerPixel   = 4;
  Display->Handoff.PixelClockHz    = (UINT64)Mode->Mode.PixelClockKhz * 1000;
  Display->Handoff.HActive         = Mode->Mode.HActive;
  Display->Handoff.HFrontPorch     = Mode->Mode.HFrontPorch;
  Display->Handoff.HSync           = Mode->Mode.HSync;
  Display->Handoff.HBackPorch      = Mode->Mode.HBackPorch;
  Display->Handoff.VActive         = Mode->Mode.VActive;
  Display->Handoff.VFrontPorch     = Mode->Mode.VFrontPorch;
  Display->Handoff.VSync           = Mode->Mode.VSync;
  Display->Handoff.VBackPorch      = Mode->Mode.VBackPorch;
  Display->Handoff.Flags           = (Mode->Mode.HSyncPositive ? DISPLAY_HANDOFF_HSYNC_POSITIVE : 0) |
                                     (Mode->Mode.VSyncPositive ? DISPLAY_HANDOFF_VSYNC_POSITIVE : 0);
  Display->Handoff.Vic             = Mode->Mode.Vic;
  //
  // Nothing here runs after ExitBootServices: DE display 0, TCON-TOP1,
  // TCON_TV0 and HDMI 0 keep the clocks, resets and PLL set above, and no
  // other firmware driver owns them (MODESET). DwHdmiInit muted the HDMI
  // interrupts (IH_MUTE 3) and set the internal DDC master to polled standard
  // mode for the 24 MHz SFR clock; HPD is PHY_STAT0 (DDC).
  //
  Display->Handoff.ReferenceClockHz = (UINT64)Mhz * 1000000;
  Display->Handoff.Capabilities     = DISPLAY_HANDOFF_CAP_MODESET | DISPLAY_HANDOFF_CAP_DDC;

  Display->DevicePath.Vendor.Header.Type    = HARDWARE_DEVICE_PATH;
  Display->DevicePath.Vendor.Header.SubType = HW_VENDOR_DP;
  SetDevicePathNodeLength (&Display->DevicePath.Vendor, sizeof (Display->DevicePath.Vendor));
  CopyGuid (&Display->DevicePath.Vendor.Guid, &gEfiCallerIdGuid);
  SetDevicePathEndNode (&Display->DevicePath.End);

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiGraphicsOutputProtocolGuid,
                  &Display->Gop,
                  &gEfiDevicePathProtocolGuid,
                  &Display->DevicePath,
                  &gDisplayHandoffProtocolGuid,
                  &Display->Handoff,
                  NULL
                  );
  DEBUG ((DEBUG_INFO, "Sun60iDisplay: HDMI %ux%u, framebuffer 0x%lx: %r\n", Mode->Mode.HActive, Mode->Mode.VActive,
    (UINT64)(UINTN)Fb, Status));
}

STATIC VOID     *mOverlaysReadyReg;
STATIC BOOLEAN  mDisplayScheduled;

STATIC
VOID
EFIAPI
OnOverlaysReady (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  STATIC CONST CHAR8 *CONST  Hdmi[] = { "allwinner,sunxi-hdmi", NULL };
  VOID                       *Fdt;
  VOID                       *Dummy;
  INT32                      Node;

  if (mDisplayScheduled) {
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gFdtOverlaysReadyProtocolGuid, NULL, &Dummy))) {
    return;
  }

  mDisplayScheduled = TRUE;
  if (Event != NULL) {
    gBS->CloseEvent (Event);
  }

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, Hdmi, NULL);
  if ((Node < 0) || !FdtHelperIsAvailable (Fdt, Node)) {
    return;
  }

  (VOID)FdtDeviceWhenReady (Fdt, Node, HdmiReady, NULL);
}

EFI_STATUS
EFIAPI
Sun60iDisplayDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Dummy;
  EFI_EVENT   Event;
  EFI_STATUS  Status;

  if (FdtHelperGetHobFdt () == NULL) {
    return EFI_NOT_FOUND;
  }

  if (!EFI_ERROR (gBS->LocateProtocol (&gFdtOverlaysReadyProtocolGuid, NULL, &Dummy))) {
    OnOverlaysReady (NULL, NULL);
    return EFI_SUCCESS;
  }

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnOverlaysReady, NULL, &Event);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->RegisterProtocolNotify (&gFdtOverlaysReadyProtocolGuid, Event, &mOverlaysReadyReg);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (Event);
    return Status;
  }

  return EFI_SUCCESS;
}
