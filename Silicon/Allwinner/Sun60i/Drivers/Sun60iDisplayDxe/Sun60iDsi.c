/** @file
  Allwinner sun60i (A733) MIPI-DSI0 bring-up for UEFI GOP:
  DE 3.5.2 -> TCON-LCD0 (VO0 TCON-TOP0) -> DSI0 v1 -> ComboPHY0 (DISPLL).

  Driven entirely by the active MIPI-DSI panel node in the live FDT (applied
  at boot by FdtOverlayDxe from compiled .dtbo overlays): reads display-timings,
  dsi,lanes, power supplies, reset-gpios, panel-init-sequence, and backlight
  directly from the overlaid DT nodes.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/FdtProvider.h>

#include "Sun60iDsiRegs.h"

/**
  Locate an enabled DSI panel node containing display-timings.
  Supports both standalone "allwinner,panel-dsi" nodes (Radxa 8HD/10FHD,
  RPi 7-inch Display 1) and child panel nodes under dsi0 (RPi Display 2).
**/
STATIC
INT32
FindActiveDsiPanel (
  IN CONST VOID  *Fdt,
  IN INT32       DsiNode
  )
{
  STATIC CONST CHAR8 *CONST  PanelCompat[] = { "allwinner,panel-dsi", NULL };
  INT32                      Node;

  for (Node = FdtHelperFindCompatible (Fdt, -1, PanelCompat, NULL);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, PanelCompat, NULL))
  {
    if (FdtSubnodeOffset (Fdt, Node, "display-timings") >= 0) {
      return Node;
    }
  }

  for (Node = FdtFirstSubnode (Fdt, DsiNode); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
    if (FdtHelperIsAvailable (Fdt, Node) && (FdtSubnodeOffset (Fdt, Node, "display-timings") >= 0)) {
      return Node;
    }
  }

  return -1;
}

STATIC
EFI_STATUS
ParsePanelTimings (
  IN  CONST VOID         *Fdt,
  IN  INT32              PanelNode,
  OUT SUN60I_DSI_RESULT  *Result
  )
{
  INT32   TimingsNode;
  INT32   ModeNode;
  UINT32  NativePhandle;
  UINT32  Lanes;

  TimingsNode = FdtSubnodeOffset (Fdt, PanelNode, "display-timings");
  if (TimingsNode < 0) {
    return EFI_NOT_FOUND;
  }

  ModeNode = -1;
  if (!EFI_ERROR (FdtHelperGetU32 (Fdt, TimingsNode, "native-mode", &NativePhandle)) && (NativePhandle != 0)) {
    ModeNode = FdtNodeOffsetByPhandle (Fdt, NativePhandle);
  }

  if (ModeNode < 0) {
    ModeNode = FdtFirstSubnode (Fdt, TimingsNode);
  }

  if (ModeNode < 0) {
    return EFI_NOT_FOUND;
  }

  if (EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "clock-frequency", &Result->PixelClockHz)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "hactive", &Result->HActive)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "hfront-porch", &Result->HFrontPorch)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "hsync-len", &Result->HSync)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "hback-porch", &Result->HBackPorch)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "vactive", &Result->VActive)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "vfront-porch", &Result->VFrontPorch)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "vsync-len", &Result->VSync)) ||
      EFI_ERROR (FdtHelperGetU32 (Fdt, ModeNode, "vback-porch", &Result->VBackPorch)))
  {
    return EFI_INVALID_PARAMETER;
  }

  Lanes = 4;
  (VOID)FdtHelperGetU32 (Fdt, PanelNode, "dsi,lanes", &Lanes);
  if ((Lanes != 1) && (Lanes != 2) && (Lanes != 4)) {
    return EFI_UNSUPPORTED;
  }

  Result->Lanes = Lanes;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EnableCompatBlock (
  IN  CONST VOID   *Fdt,
  IN  CONST CHAR8  *Compat,
  IN  BOOLEAN      RequireAvailable,
  OUT INT32        *OutNode OPTIONAL,
  OUT UINTN        *OutBase
  )
{
  INT32       Node;
  UINT64      Reg;
  EFI_STATUS  Status;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, Compat);
  if ((Node < 0) || (RequireAvailable && !FdtHelperIsAvailable (Fdt, Node)) ||
      EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Reg, NULL)))
  {
    return EFI_NOT_FOUND;
  }

  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDsi: %a enable failed: %r\n", Compat, Status));
    return Status;
  }

  *OutBase = (UINTN)Reg;
  if (OutNode != NULL) {
    *OutNode = Node;
  }

  return EFI_SUCCESS;
}

/**
  Execute a DT "panel-init-sequence" byte stream:
    [data_type, delay_ms, payload_len, payload[0..payload_len-1]] ...
  and capture short wake commands (0x11/0x29) into Result->InitSeq for OS handoff.
**/
STATIC
EFI_STATUS
SendPanelInitSequence (
  IN     CONST VOID         *Fdt,
  IN     INT32              PanelNode,
  IN     UINTN              DsiBase,
  IN OUT SUN60I_DSI_RESULT  *Result
  )
{
  CONST UINT8  *Seq;
  INT32        SeqLen;
  INT32        Pos;
  UINT32       CmdCount;
  EFI_STATUS   Status;

  Seq = FdtGetProp (Fdt, PanelNode, "panel-init-sequence", &SeqLen);
  if ((Seq == NULL) || (SeqLen <= 0)) {
    //
    // Minimal default: SLPOUT (0x11) + DISPON (0x29).
    //
    Status = Sun60iDsiSendLpShort (DsiBase, DSI_DT_DCS_WR_0P, 0x11, 0);
    if (!EFI_ERROR (Status)) {
      MicroSecondDelay (120 * 1000);
      Status = Sun60iDsiSendLpShort (DsiBase, DSI_DT_DCS_WR_0P, 0x29, 0);
      MicroSecondDelay (20 * 1000);
    }

    return Status;
  }

  CmdCount             = 0;
  Result->InitSeqBytes = 0;

  for (Pos = 0; Pos + 3 <= SeqLen; ) {
    UINT8  Dt      = Seq[Pos + 0];
    UINT8  DelayMs = Seq[Pos + 1];
    UINT8  Len     = Seq[Pos + 2];

    Pos += 3;
    if ((Len == 0) || (Pos + (INT32)Len > SeqLen)) {
      DEBUG ((DEBUG_ERROR, "Sun60iDsi: malformed panel-init-sequence at offset %d\n", Pos - 3));
      return EFI_INVALID_PARAMETER;
    }

    switch (Dt) {
      case DSI_DT_DCS_WR_0P:
        Status = Sun60iDsiSendLpShort (DsiBase, Dt, Seq[Pos], 0);
        break;
      case DSI_DT_DCS_WR_1P:
        Status = Sun60iDsiSendLpShort (DsiBase, Dt, Seq[Pos], (Len >= 2) ? Seq[Pos + 1] : 0);
        break;
      case DSI_DT_GEN_WR_LONG:
      case DSI_DT_DCS_WR_LONG:
        Status = Sun60iDsiSendLpLong (DsiBase, Dt, &Seq[Pos], Len);
        break;
      default:
        if (Len == 1) {
          Status = Sun60iDsiSendLpShort (DsiBase, Dt, Seq[Pos], 0);
        } else if (Len == 2) {
          Status = Sun60iDsiSendLpShort (DsiBase, Dt, Seq[Pos], Seq[Pos + 1]);
        } else {
          Status = Sun60iDsiSendLpLong (DsiBase, Dt, &Seq[Pos], Len);
        }

        break;
    }

    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Sun60iDsi: init cmd[%u] dt=0x%02x len=%u d0=0x%02x failed: %r\n",
        CmdCount, Dt, Len, Seq[Pos], Status));
      return Status;
    }

    //
    // Record short DCS wake commands (SLPOUT 0x11 / DISPON 0x29) for OS handoff.
    //
    if ((Dt == DSI_DT_DCS_WR_0P) && (Len == 1) && ((Seq[Pos] == 0x11U) || (Seq[Pos] == 0x29U)) &&
        (Result->InitSeqBytes + 4U <= sizeof (Result->InitSeq)))
    {
      Result->InitSeq[Result->InitSeqBytes++] = (DelayMs != 0) ? DelayMs : 20U;
      Result->InitSeq[Result->InitSeqBytes++] = Dt;
      Result->InitSeq[Result->InitSeqBytes++] = 1;
      Result->InitSeq[Result->InitSeqBytes++] = Seq[Pos];
    }

    if (DelayMs > 0) {
      MicroSecondDelay ((UINTN)DelayMs * 1000);
    } else {
      MicroSecondDelay (50);
    }

    Pos += Len;
    CmdCount++;
  }

  DEBUG ((DEBUG_INFO, "Sun60iDsi: sent %u panel-init-sequence command(s) (%d bytes)\n", CmdCount, SeqLen));
  return EFI_SUCCESS;
}

STATIC
VOID
EnablePanelBacklight (
  IN CONST VOID  *Fdt,
  IN INT32       PanelNode
  )
{
  UINT32           BlPhandle;
  INT32            BlNode;
  CONST UINT32     *Pwms;
  INT32            PwmsLen;
  FDT_DEVICE_GPIO  Gpio;

  if (EFI_ERROR (FdtHelperGetU32 (Fdt, PanelNode, "backlight", &BlPhandle)) || (BlPhandle == 0)) {
    return;
  }

  BlNode = FdtNodeOffsetByPhandle (Fdt, BlPhandle);
  if ((BlNode < 0) || !FdtHelperIsAvailable (Fdt, BlNode)) {
    return;
  }

  Pwms = FdtGetProp (Fdt, BlNode, "pwms", &PwmsLen);
  if ((Pwms != NULL) && (PwmsLen >= (INT32)(3 * sizeof (UINT32)))) {
    INT32        PwmCtrl   = FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (Pwms[0]));
    CONST CHAR8  *PwmCompat;
    INT32        PwmCompatLen = 0;

    PwmCompat = (PwmCtrl >= 0) ? FdtGetProp (Fdt, PwmCtrl, "compatible", &PwmCompatLen) : NULL;
    if ((PwmCtrl >= 0) && (PwmCompat != NULL) && (PwmCompatLen > 0)) {
      if (FdtStringListContains (PwmCompat, PwmCompatLen, "allwinner,sunxi-pwm-v203") == 1) {
        UINT32  Ch       = Fdt32ToCpu (Pwms[1]);
        UINT32  PeriodNs = Fdt32ToCpu (Pwms[2]);
        UINT32  Flags    = (PwmsLen >= (INT32)(4 * sizeof (UINT32))) ? Fdt32ToCpu (Pwms[3]) : 0;
        CHAR8   ChCompat[32];
        INT32   ChNode;
        UINT64  PwmBase;

        AsciiSPrint (ChCompat, sizeof (ChCompat), "allwinner,sunxi-pwm%u", Ch);
        ChNode = FdtNodeOffsetByCompatible (Fdt, -1, ChCompat);
        if ((ChNode >= 0) &&
            !EFI_ERROR (FdtHelperGetReg (Fdt, PwmCtrl, 0, &PwmBase, NULL)) &&
            !EFI_ERROR (FdtDeviceEnable (Fdt, PwmCtrl)) &&
            !EFI_ERROR (FdtDeviceSetPinctrlState (Fdt, ChNode, "active")))
        {
          UINT32  Pair   = Ch / 2;
          UINT32  Period = (PeriodNs > 0) ? (UINT32)DivU64x32 (MultU64x32 (24000000U, PeriodNs), 1000000000U) : 600U;
          UINT32  Duty;
          UINT32  Val;
          UINT32  Wait;

          if (Period < 2) {
            Period = 600U;
          }

          Duty = (Period * 60U) / 100U;
          Val  = MmioRead32 ((UINTN)PwmBase + PWM_PCCR (Pair));
          Val &= ~((3U << 7) | 0xFU); // 24 MHz / 1
          MmioWrite32 ((UINTN)PwmBase + PWM_PCCR (Pair), Val);
          MmioOr32 ((UINTN)PwmBase + PWM_PCGR, 1U << Ch);
          MmioAnd32 ((UINTN)PwmBase + PWM_PCGR, ~(1U << (16 + Ch)));

          Val = MmioRead32 ((UINTN)PwmBase + PWM_PCR (Ch));
          Val &= ~(0xFFU | PWM_PCR_ACT_HIGH | BIT9);
          if ((Flags & 1U) == 0) {
            Val |= PWM_PCR_ACT_HIGH;
          }

          MmioWrite32 ((UINTN)PwmBase + PWM_PCR (Ch), Val);
          for (Wait = 0; Wait < 1000 && (MmioRead32 ((UINTN)PwmBase + PWM_PCR (Ch)) & PWM_PCR_PERIOD_BUSY) != 0; Wait++) {
          }

          MmioWrite32 ((UINTN)PwmBase + PWM_PPR (Ch), ((Period - 1U) << 16) | Duty);
          MmioOr32 ((UINTN)PwmBase + PWM_PER, 1U << Ch);
          DEBUG ((DEBUG_INFO, "Sun60iDsi: PWM ch%u started (period=%u duty=%u %a)\n",
            Ch, Period, Duty, ((Flags & 1U) != 0) ? "inverted" : "normal"));
        }
      } else if (FdtStringListContains (PwmCompat, PwmCompatLen, "pwm-gpio") == 1) {
        if (!EFI_ERROR (FdtDeviceGetGpio (Fdt, PwmCtrl, "pwm", 0, &Gpio))) {
          (VOID)Gpio.Provider->SetDirection (Gpio.Provider, Gpio.Cells, Gpio.CellCount, FdtGpioOutput, TRUE);
          DEBUG ((DEBUG_INFO, "Sun60iDsi: pwm-gpio backlight driven HIGH\n"));
        }
      }
    }
  }

  if (!EFI_ERROR (FdtDeviceGetGpio (Fdt, BlNode, "enable", 0, &Gpio)) ||
      !EFI_ERROR (FdtDeviceGetGpio (Fdt, BlNode, "enable-gpio", 0, &Gpio)))
  {
    (VOID)Gpio.Provider->SetDirection (Gpio.Provider, Gpio.Cells, Gpio.CellCount, FdtGpioOutput, TRUE);
    DEBUG ((DEBUG_INFO, "Sun60iDsi: backlight enable-gpio driven HIGH\n"));
  }
}

STATIC
VOID
TeardownPanel (
  IN UINTN  TconBase,
  IN UINTN  DsiBase,
  IN UINTN  PhyBase
  )
{
  Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 31, 1, 0);
  MmioWrite32 (DsiBase + DSI_GCTL, 0);
  Sun60iDsiSetBits32 (PhyBase, PHY_GCTL, 0, 1, 0);
  MmioWrite32 (PhyBase + PHY_PLL_REG0, 0);
  MmioWrite32 (PhyBase + PHY_COMBO_REG0, 0);
  MmioWrite32 (PhyBase + PHY_ANA2, 0);
  MmioWrite32 (PhyBase + PHY_ANA3, 0);
}

EFI_STATUS
Sun60iDsiTryBringUp (
  IN  CONST VOID            *Fdt,
  IN  UINTN                 DeBase,
  IN  UINT32                DcxoMhz,
  OUT EFI_PHYSICAL_ADDRESS  *FbBase,
  OUT UINTN                 *FbPages,
  OUT SUN60I_DSI_RESULT     *Result
  )
{
  INT32                   DsiNode;
  INT32                   PanelNode;
  UINTN                   Vo0Base, TconBase, DsiBase, PhyBase;
  UINT64                  DsiReg;
  FDT_REGULATOR_PROTOCOL  *Pwr0 = NULL;
  FDT_REGULATOR_PROTOCOL  *Pwr1 = NULL;
  FDT_DEVICE_GPIO         RstGpio, BlEnGpio;
  BOOLEAN                 HasRst = FALSE;
  UINT32                  PwrDelayMs = 20;
  UINT32                  RstDelayMs = 20;
  UINT32                  BlPhandle;
  DISPLL_CFG              Pll;
  EFI_STATUS              Status;
  UINT8                   PwrModeAfter = 0;
  UINTN                   Pages;
  EFI_PHYSICAL_ADDRESS    FbAddr;
  UINT32                  Line0, Line1;
  UINT64                  T0, T1, Freq;
  UINT32                  PrevLine, CurLine, Wraps;

  ZeroMem (Result, sizeof (*Result));

  DsiNode = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,dsi0");
  if ((DsiNode < 0) || !FdtHelperIsAvailable (Fdt, DsiNode) ||
      EFI_ERROR (FdtHelperGetReg (Fdt, DsiNode, 0, &DsiReg, NULL)))
  {
    return EFI_NOT_FOUND;
  }

  PanelNode = FindActiveDsiPanel (Fdt, DsiNode);
  if (PanelNode < 0) {
    DEBUG ((DEBUG_INFO, "Sun60iDsi: no active overlaid DSI panel node; skipping DSI0\n"));
    return EFI_NOT_FOUND;
  }

  Status = ParsePanelTimings (Fdt, PanelNode, Result);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDsi: invalid timings on panel \"%a\": %r\n",
      FdtGetName ((VOID *)Fdt, PanelNode, NULL), Status));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "Sun60iDsi: active panel \"%a\" (%ux%u, %u lanes, pclk=%u Hz)\n",
    FdtGetName ((VOID *)Fdt, PanelNode, NULL),
    Result->HActive, Result->VActive, Result->Lanes, Result->PixelClockHz));

  if (!Sun60iDsiCalcDispll (DcxoMhz * 1000000U, Result->PixelClockHz, Result->Lanes, &Pll)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDsi: DISPLL calculation failed for pclk=%u lanes=%u\n",
      Result->PixelClockHz, Result->Lanes));
    return EFI_UNSUPPORTED;
  }

  //
  // VO0 (allwinner,tcon-top0) may remain "disabled" in the vendor DTS even
  // when overlays enable dlcd0/dsi0/dsi0combophy; enable its clocks/domain here.
  //
  Status = EnableCompatBlock (Fdt, "allwinner,tcon-top0", FALSE, NULL, &Vo0Base);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EnableCompatBlock (Fdt, "allwinner,tcon-lcd", TRUE, NULL, &TconBase);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EnableCompatBlock (Fdt, "allwinner,sunxi-dsi-combo-phy0,sun60iw2", TRUE, NULL, &PhyBase);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DsiBase = (UINTN)DsiReg;
  if (EFI_ERROR (FdtDeviceSetPinctrlState (Fdt, DsiNode, "default"))) {
    (VOID)FdtDeviceSetPinctrlState (Fdt, DsiNode, "active");
  }

  (VOID)FdtDeviceEnableClock (Fdt, DsiNode, "dsi_clk", TRUE);
  (VOID)FdtDeviceEnableClock (Fdt, DsiNode, "dsi_gating_clk", TRUE);
  (VOID)FdtDeviceSetResets (Fdt, DsiNode, FALSE);

  //
  // Keep backlight off during panel init to prevent flash/flicker.
  //
  if (!EFI_ERROR (FdtHelperGetU32 (Fdt, PanelNode, "backlight", &BlPhandle)) && (BlPhandle != 0)) {
    INT32  BlNode = FdtNodeOffsetByPhandle (Fdt, BlPhandle);
    if ((BlNode >= 0) &&
        (!EFI_ERROR (FdtDeviceGetGpio (Fdt, BlNode, "enable", 0, &BlEnGpio)) ||
         !EFI_ERROR (FdtDeviceGetGpio (Fdt, BlNode, "enable-gpio", 0, &BlEnGpio))))
    {
      (VOID)BlEnGpio.Provider->SetDirection (BlEnGpio.Provider, BlEnGpio.Cells, BlEnGpio.CellCount, FdtGpioOutput, FALSE);
    }
  }

  (VOID)FdtDeviceGetSupply (Fdt, PanelNode, "power0", &Pwr0);
  (VOID)FdtDeviceGetSupply (Fdt, PanelNode, "power1", &Pwr1);
  if (Pwr0 != NULL) {
    (VOID)Pwr0->Enable (Pwr0, TRUE);
  }

  if (Pwr1 != NULL) {
    (VOID)Pwr1->Enable (Pwr1, TRUE);
  }

  (VOID)FdtHelperGetU32 (Fdt, PanelNode, "power-delay-ms", &PwrDelayMs);
  MicroSecondDelay ((UINTN)MAX (PwrDelayMs, 20U) * 1000);

  HasRst = !EFI_ERROR (FdtDeviceGetGpio (Fdt, PanelNode, "reset", 0, &RstGpio));
  (VOID)FdtHelperGetU32 (Fdt, PanelNode, "reset-delay-ms", &RstDelayMs);

  /* Switch CCU DSI0_CLK (0x02002000 + 0x1580) to PLL_PERI0_150M (mux=2, M=0, gate=1) */
  MmioWrite32 (0x02002000 + 0x1580, BIT31 | (2U << 24));

  Sun60iDsiSetBits32 (Vo0Base, VO0_DSI_SRC_SEL, 0, 1, 0);
  Sun60iDsiSetBits32 (Vo0Base, VO0_CLK_SRC, 0, 1, 1);
  Sun60iDsiSetBits32 (Vo0Base, VO0_CLK_SRC, 4, 1, 1);
  Sun60iDsiSetBits32 (Vo0Base, VO0_CLK_GATE, 16, 1, 1);

  if ((MmioRead32 (DsiBase + DSI_GCTL) & 1U) != 0) {
    MmioOr32 (DsiBase + DSI_JUMP_CFG0, BIT28);
    MicroSecondDelay (30 * 1000);
    MmioAnd32 (DsiBase + DSI_JUMP_CFG0, ~BIT28);
    Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 31, 1, 0);
    MmioWrite32 (DsiBase + DSI_GCTL, 0);
  }

  (VOID)FdtDeviceSetResets (Fdt, DsiNode, TRUE);
  MicroSecondDelay (50);
  (VOID)FdtDeviceSetResets (Fdt, DsiNode, FALSE);
  MicroSecondDelay (50);

  Sun60iDsiPhyPowerOnLp (PhyBase, Result->Lanes);
  Sun60iDsiProgramVideo (DsiBase, Result);
  (VOID)Sun60iDsiEnterLp11 (DsiBase);
  MicroSecondDelay (10 * 1000);

  /* Panel reset pulse while lanes are explicitly in LP11 */
  if (HasRst) {
    (VOID)RstGpio.Provider->SetDirection (RstGpio.Provider, RstGpio.Cells, RstGpio.CellCount, FdtGpioOutput, TRUE);
    MicroSecondDelay (10 * 1000);
    (VOID)RstGpio.Provider->Set (RstGpio.Provider, RstGpio.Cells, RstGpio.CellCount, FALSE);
    MicroSecondDelay ((UINTN)MAX (RstDelayMs, 20U) * 1000);
    (VOID)RstGpio.Provider->Set (RstGpio.Provider, RstGpio.Cells, RstGpio.CellCount, TRUE);
    MicroSecondDelay (130 * 1000);
  }

  DEBUG ((DEBUG_INFO, "Sun60iDsi: DISPLL ref=%uMHz N=%u M0=%u M1=%u M2=%u M3=%u VCO=%u HS=%u LS=%u\n",
    DcxoMhz, Pll.N, Pll.M0, Pll.M1, Pll.M2, Pll.M3, Pll.VcoHz, Pll.HsHz, Pll.LsHz));

  Status = SendPanelInitSequence (Fdt, PanelNode, DsiBase, Result);
  if (EFI_ERROR (Status)) {
    TeardownPanel (TconBase, DsiBase, PhyBase);
    return Status;
  }

  DEBUG ((DEBUG_INFO, "Sun60iDsi: DCS BTA post-init: 0x0A=%r(0x%02x)\n",
    Sun60iDsiReadDcs1 (DsiBase, 0x0A, &PwrModeAfter), PwrModeAfter));

  /* Allocate reserved WC framebuffer below 4 GiB */
  Pages  = MAX (EFI_SIZE_TO_PAGES ((UINTN)Result->HActive * Result->VActive * 4),
                EFI_SIZE_TO_PAGES (SUN60I_DSI_FB_RESERVE_BYTES));
  FbAddr = MAX_UINT32;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, Pages, &FbAddr);
  if (EFI_ERROR (Status)) {
    Pages  = EFI_SIZE_TO_PAGES ((UINTN)Result->HActive * Result->VActive * 4);
    FbAddr = MAX_UINT32;
    Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, Pages, &FbAddr);
  }

  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (FbAddr, EFI_PAGES_TO_SIZE (Pages), EFI_MEMORY_WC);
    if (EFI_ERROR (Status)) {
      gBS->FreePages (FbAddr, Pages);
    }
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDsi: framebuffer alloc failed: %r\n", Status));
    TeardownPanel (TconBase, DsiBase, PhyBase);
    return Status;
  }

  ZeroMem ((VOID *)(UINTN)FbAddr, (UINTN)Result->HActive * Result->VActive * 4);

  Status = Sun60iDsiPhyLockDispll (PhyBase, &Pll);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Sun60iDsi: DISPLL lock failed (DBG0=0x%08x)\n", MmioRead32 (PhyBase + PHY_DBG0)));
    gBS->FreePages (FbAddr, Pages);
    TeardownPanel (TconBase, DsiBase, PhyBase);
    return Status;
  }

  Sun60iDsiProgramDe (DeBase, Result, FbAddr);
  Sun60iDsiProgramTconLcd0 (Vo0Base, TconBase, Result);

  /* Start DSI0 HS video loop */
  Sun60iDsiStartInst (
    DsiBase,
    (INST_HSC << (4 * INST_LP11)) |
    (INST_NOP << (4 * INST_HSC))  |
    (INST_HSD << (4 * INST_NOP))  |
    (INST_DLY << (4 * INST_HSD))  |
    (INST_NOP << (4 * INST_DLY))  |
    (INST_END << (4 * INST_HSCEXIT))
    );

  MicroSecondDelay (20 * 1000);
  MmioOr32 (DsiBase + DSI_DEBUG_INST, BIT1 | BIT0);
  MicroSecondDelay (40 * 1000);

  Line0 = MmioRead32 (DsiBase + DSI_DEBUG_VID0) & 0x1FFFU;
  MicroSecondDelay (2 * 1000);
  Line1 = MmioRead32 (DsiBase + DSI_DEBUG_VID0) & 0x1FFFU;

  Freq     = GetPerformanceCounterProperties (NULL, NULL);
  PrevLine = Line1;
  Wraps    = 0;
  T0       = 0;
  T1       = 0;
  for (UINT32 Step = 0; Step < 20000 && Wraps < 4; Step++) {
    CurLine = MmioRead32 (DsiBase + DSI_DEBUG_VID0) & 0x1FFFU;
    if (CurLine + 500 < PrevLine) {
      if (Wraps == 0) {
        T0 = GetPerformanceCounter ();
      } else if (Wraps == 3) {
        T1 = GetPerformanceCounter ();
      }

      Wraps++;
    }

    PrevLine = CurLine;
    MicroSecondDelay (10);
  }

  if ((Wraps >= 4) && (Freq > 0) && (T1 > T0)) {
    UINT64  FrameUs = DivU64x64Remainder (MultU64x32 (T1 - T0, 1000000), MultU64x32 (Freq, 3), NULL);
    DEBUG ((DEBUG_INFO, "Sun60iDsi: video running (line %u->%u, frame=%lu us, ~%lu.%lu Hz, DBG0=0x%08x INST=0x%08x)\n",
      Line0, Line1, FrameUs,
      (FrameUs > 0) ? DivU64x64Remainder (1000000, FrameUs, NULL) : 0,
      (FrameUs > 0) ? DivU64x64Remainder (10000000, FrameUs, NULL) % 10 : 0,
      MmioRead32 (PhyBase + PHY_DBG0), MmioRead32 (DsiBase + DSI_DEBUG_INST)));
  }

  EnablePanelBacklight (Fdt, PanelNode);

  *FbBase  = FbAddr;
  *FbPages = Pages;
  return EFI_SUCCESS;
}
