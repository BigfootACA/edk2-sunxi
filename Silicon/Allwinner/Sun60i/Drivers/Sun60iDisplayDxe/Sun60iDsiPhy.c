/** @file
  Allwinner sun60i (A733) MIPI-DSI0 low-level hardware programming:
  ComboPHY0 + DISPLL, DSI0 LP/BTA & video timing, DE 3.5.2, and TCON-LCD0.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#include "Sun60iDsiRegs.h"

VOID
Sun60iDsiSetBits32 (
  IN UINTN   Base,
  IN UINT32  Off,
  IN UINT32  Shift,
  IN UINT32  Width,
  IN UINT32  Val
  )
{
  UINT32  Mask;
  UINT32  Reg;

  Mask = (Width >= 32) ? 0xFFFFFFFFU : (((1U << Width) - 1U) << Shift);
  Reg  = MmioRead32 (Base + Off);
  Reg  = (Reg & ~Mask) | ((Val << Shift) & Mask);
  MmioWrite32 (Base + Off, Reg);
}

STATIC
UINT8
DsiCalcEcc (
  IN UINT32  Hdr24
  )
{
  STATIC CONST UINT32  Masks[6] = {
    0x00F12CB7U, 0x00F2555BU, 0x00749A6DU,
    0x00B8E38EU, 0x00DF03F0U, 0x00EFFC00U
  };
  UINT8   Ecc;
  UINT32  P;
  UINT32  H;

  Ecc = 0;
  H   = Hdr24 & 0x00FFFFFFU;
  for (P = 0; P < 6; P++) {
    UINT32  V = H & Masks[P];
    V ^= V >> 16;
    V ^= V >> 8;
    V ^= V >> 4;
    V ^= V >> 2;
    V ^= V >> 1;
    Ecc |= (UINT8)((V & 1U) << P);
  }

  return Ecc;
}

STATIC
UINT16
DsiCalcCrc16Buf (
  IN CONST UINT8  *Buf,
  IN UINT32       Count
  )
{
  UINT16  Crc;
  UINT32  I;
  UINT32  B;

  Crc = 0xFFFFU;
  for (I = 0; I < Count; I++) {
    UINT8  Cur = Buf[I];
    for (B = 0; B < 8; B++) {
      if (((Crc ^ Cur) & 1U) != 0) {
        Crc = (UINT16)((Crc >> 1) ^ 0x8408U);
      } else {
        Crc = (UINT16)(Crc >> 1);
      }

      Cur >>= 1;
    }
  }

  return Crc;
}

STATIC
UINT16
DsiCalcCrc16Repeat (
  IN UINT8   ByteVal,
  IN UINT32  Count
  )
{
  UINT16  Crc;
  UINT32  I;
  UINT32  B;

  Crc = 0xFFFFU;
  for (I = 0; I < Count; I++) {
    UINT8  Cur = ByteVal;
    for (B = 0; B < 8; B++) {
      if (((Crc ^ Cur) & 1U) != 0) {
        Crc = (UINT16)((Crc >> 1) ^ 0x8408U);
      } else {
        Crc = (UINT16)(Crc >> 1);
      }

      Cur >>= 1;
    }
  }

  return Crc;
}

STATIC
UINT32
MakeShortHdr (
  IN UINT8  Vc,
  IN UINT8  Dt,
  IN UINT8  D0,
  IN UINT8  D1
  )
{
  UINT32  Hdr;

  Hdr = (UINT32)((Dt & 0x3FU) | ((Vc & 0x03U) << 6)) |
        ((UINT32)D0 << 8) |
        ((UINT32)D1 << 16);
  return Hdr | ((UINT32)DsiCalcEcc (Hdr) << 24);
}

STATIC
UINT32
MakeLongHdr (
  IN UINT8   Vc,
  IN UINT8   Dt,
  IN UINT16  Wc
  )
{
  UINT32  Hdr;

  Hdr = (UINT32)((Dt & 0x3FU) | ((Vc & 0x03U) << 6)) |
        ((UINT32)Wc << 8);
  return Hdr | ((UINT32)DsiCalcEcc (Hdr) << 24);
}

STATIC
UINT32
MakeInstWord (
  IN UINT32  Mode,
  IN UINT32  Esc,
  IN UINT32  Pkt,
  IN UINT32  Cen,
  IN UINT32  Den
  )
{
  return (Den & 0xFU) |
         ((Cen & 1U) << 4) |
         ((Pkt & 0xFU) << 20) |
         ((Esc & 0xFU) << 24) |
         ((Mode & 0xFU) << 28);
}

BOOLEAN
Sun60iDsiCalcDispll (
  IN  UINT32      RefHz,
  IN  UINT32      PixelClkHz,
  IN  UINT32      Lanes,
  OUT DISPLL_CFG  *Out
  )
{
  UINT32  LcdDiv;
  UINT64  TargetHs;
  UINT32  M;
  UINT64  VcoIdeal;
  UINT32  N;
  UINT64  Vco;
  UINT32  M0, M1, M2, M3;
  UINT32  LsDiv;

  LcdDiv   = 24 / Lanes;                          // RGB888 24 bpp
  TargetHs = MultU64x32 (PixelClkHz, LcdDiv);     // Non-burst video mode

  /*
   * Match BSP sunxi_displl_clk_set_rate: pick the lowest VCO >= 1260 MHz
   * so HS/LS dividers keep VCO near ~1.27 GHz (where A733 ComboPHY locks
   * cleanly and Radxa Display 8HD syncs without phase drift).
   */
  for (M = 1; M <= 64; M++) {
    VcoIdeal = MultU64x32 (TargetHs, M);
    if (VcoIdeal >= 1260000000ULL) {
      break;
    }
  }

  if ((M > 64) || (VcoIdeal > 2520000000ULL)) {
    return FALSE;
  }

  N = (UINT32)DivU64x32 (VcoIdeal + RefHz / 2, RefHz);
  if ((N < 12) || (N > 255)) {
    return FALSE;
  }

  Vco = MultU64x32 (RefHz, N);
  if (Vco < 1260000000ULL) {
    N++;
    Vco = MultU64x32 (RefHz, N);
  }

  if ((N > 255) || (Vco > 2520000000ULL)) {
    return FALSE;
  }

  /* Factor HS divider M = M0 * M1 (M0 in 1..4, M1 in 1..16) */
  M0 = 1;
  M1 = M;
  if (M1 > 16) {
    for (M0 = 2; M0 <= 4; M0++) {
      if (((M % M0) == 0) && ((M / M0) <= 16)) {
        M1 = M / M0;
        break;
      }
    }

    if (M1 > 16) {
      return FALSE;
    }
  }

  /* Factor LS divider M * LcdDiv = M2 * M3 (M2 in 1..4, M3 in 1..16) */
  LsDiv = M * LcdDiv;
  if (((LsDiv % 3) == 0) && ((LsDiv / 3) <= 16)) {
    M2 = 3;
    M3 = LsDiv / 3;
  } else if (((LsDiv % 4) == 0) && ((LsDiv / 4) <= 16)) {
    M2 = 4;
    M3 = LsDiv / 4;
  } else if (((LsDiv % 2) == 0) && ((LsDiv / 2) <= 16)) {
    M2 = 2;
    M3 = LsDiv / 2;
  } else if (LsDiv <= 16) {
    M2 = 1;
    M3 = LsDiv;
  } else {
    return FALSE;
  }

  Out->N     = N;
  Out->M0    = M0 - 1;
  Out->M1    = M1 - 1;
  Out->M2    = M2 - 1;
  Out->M3    = M3 - 1;
  Out->VcoHz = (UINT32)Vco;
  Out->HsHz  = (UINT32)DivU64x32 (Vco, M0 * M1);
  Out->LsHz  = (UINT32)DivU64x32 (Vco, M2 * M3);
  return TRUE;
}

VOID
Sun60iDsiStartInst (
  IN UINTN   DsiBase,
  IN UINT32  JumpSel
  )
{
  MmioWrite32 (DsiBase + DSI_JUMP_SEL, JumpSel);
  Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 0);
  Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 1);
}

EFI_STATUS
Sun60iDsiEnterLp11 (
  IN UINTN  DsiBase
  )
{
  UINT32  T;

  Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 0);
  Sun60iDsiStartInst (DsiBase, (INST_END << (4 * INST_LP11)));

  for (T = 0; T < 500; T++) {
    if ((MmioRead32 (DsiBase + DSI_BASIC_CTL0) & 1U) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}

EFI_STATUS
Sun60iDsiSendLpShort (
  IN UINTN  DsiBase,
  IN UINT8  Dt,
  IN UINT8  D0,
  IN UINT8  D1
  )
{
  UINT32  Pkt;
  UINT32  T;

  for (T = 0; T < 500; T++) {
    if ((MmioRead32 (DsiBase + DSI_BASIC_CTL0) & 1U) == 0) {
      break;
    }

    MicroSecondDelay (10);
  }

  Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 0);
  Pkt = MakeShortHdr (0, Dt, D0, D1);
  MmioWrite32 (DsiBase + DSI_CMD_TX, Pkt);
  Sun60iDsiSetBits32 (DsiBase, DSI_CMD_CTL, 0, 8, 3); // 4 bytes -> tx_size = 3
  Sun60iDsiStartInst (DsiBase, (INST_LPDT << (4 * INST_LP11)) | (INST_END << (4 * INST_LPDT)));

  for (T = 0; T < 500; T++) {
    if ((MmioRead32 (DsiBase + DSI_BASIC_CTL0) & 1U) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}

EFI_STATUS
Sun60iDsiSendLpLong (
  IN UINTN        DsiBase,
  IN UINT8        Dt,
  IN CONST UINT8  *Payload,
  IN UINT16       Length
  )
{
  UINT8   Pkt[256];
  UINT32  Hdr;
  UINT16  Crc;
  UINT32  TotalBytes;
  UINT32  Words;
  UINT32  Idx;
  UINT32  T;

  if ((Payload == NULL) || (Length == 0) || ((UINT32)Length + 6U > sizeof (Pkt))) {
    return EFI_INVALID_PARAMETER;
  }

  for (T = 0; T < 500; T++) {
    if ((MmioRead32 (DsiBase + DSI_BASIC_CTL0) & 1U) == 0) {
      break;
    }

    MicroSecondDelay (10);
  }

  ZeroMem (Pkt, sizeof (Pkt));
  Hdr = MakeLongHdr (0, Dt, Length);
  Pkt[0] = (UINT8)(Hdr & 0xFFU);
  Pkt[1] = (UINT8)((Hdr >> 8) & 0xFFU);
  Pkt[2] = (UINT8)((Hdr >> 16) & 0xFFU);
  Pkt[3] = (UINT8)((Hdr >> 24) & 0xFFU);
  CopyMem (&Pkt[4], Payload, Length);
  Crc = DsiCalcCrc16Buf (Payload, Length);
  Pkt[4 + Length] = (UINT8)(Crc & 0xFFU);
  Pkt[5 + Length] = (UINT8)((Crc >> 8) & 0xFFU);

  TotalBytes = (UINT32)Length + 6U;
  Words      = (TotalBytes + 3U) / 4U;

  Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 0);
  for (Idx = 0; Idx < Words; Idx++) {
    UINT32  Word = (UINT32)Pkt[Idx * 4 + 0] |
                   ((UINT32)Pkt[Idx * 4 + 1] << 8) |
                   ((UINT32)Pkt[Idx * 4 + 2] << 16) |
                   ((UINT32)Pkt[Idx * 4 + 3] << 24);
    MmioWrite32 (DsiBase + DSI_CMD_TX + Idx * 4, Word);
  }

  Sun60iDsiSetBits32 (DsiBase, DSI_CMD_CTL, 0, 8, TotalBytes - 1U);
  Sun60iDsiStartInst (DsiBase, (INST_LPDT << (4 * INST_LP11)) | (INST_END << (4 * INST_LPDT)));

  for (T = 0; T < 1000; T++) {
    if ((MmioRead32 (DsiBase + DSI_BASIC_CTL0) & 1U) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}

EFI_STATUS
Sun60iDsiReadDcs1 (
  IN  UINTN  DsiBase,
  IN  UINT8  Cmd,
  OUT UINT8  *OutVal
  )
{
  UINT32  Pkt;
  UINT32  T;
  UINT32  Ctl;
  UINT32  Rx0;
  UINT8   Dt;

  (VOID)Sun60iDsiSendLpShort (DsiBase, DSI_DT_MAX_RET_SIZE, 1, 0);
  MicroSecondDelay (200);

  Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 0);
  /* Clear sticky RX/TX status flags (W1C) and stale RX0 data before BTA */
  MmioWrite32 (DsiBase + DSI_CMD_CTL, BIT26 | BIT25 | BIT10 | BIT9);
  MmioWrite32 (DsiBase + DSI_CMD_RX0, 0);
  Pkt = MakeShortHdr (0, DSI_DT_DCS_RD_0P, Cmd, 0);
  MmioWrite32 (DsiBase + DSI_CMD_TX, Pkt);
  Sun60iDsiSetBits32 (DsiBase, DSI_CMD_CTL, 0, 8, 3);

  /* DSI_START_LPRX: LP11 -> LPDT -> DLY -> TBA -> END */
  Sun60iDsiStartInst (
    DsiBase,
    (INST_LPDT << (4 * INST_LP11)) |
    (INST_DLY  << (4 * INST_LPDT)) |
    (INST_TBA  << (4 * INST_DLY))  |
    (INST_END  << (4 * INST_TBA))
    );

  for (T = 0; T < 200; T++) {
    if ((MmioRead32 (DsiBase + DSI_BASIC_CTL0) & 1U) == 0) {
      break;
    }

    MicroSecondDelay (10);
  }

  if (T >= 200) {
    Sun60iDsiSetBits32 (DsiBase, DSI_BASIC_CTL0, 0, 1, 0);
    MmioWrite32 (DsiBase + DSI_GCTL, 0);
    MicroSecondDelay (10);
    MmioWrite32 (DsiBase + DSI_GCTL, 1);
    return EFI_TIMEOUT;
  }

  Ctl = MmioRead32 (DsiBase + DSI_CMD_CTL);
  Rx0 = MmioRead32 (DsiBase + DSI_CMD_RX0);
  if ((Ctl & BIT25) == 0) {
    return EFI_NO_RESPONSE;
  }

  if ((Ctl & BIT26) != 0) {
    return EFI_DEVICE_ERROR;
  }

  /* Validate MIPI-DSI short read response DT (VC=0): DCS 0x21/0x22, Generic 0x11/0x12 */
  Dt = (UINT8)(Rx0 & 0xFFU);
  if ((Dt != 0x21U) && (Dt != 0x22U) && (Dt != 0x11U) && (Dt != 0x12U)) {
    return EFI_DEVICE_ERROR;
  }

  *OutVal = (UINT8)((Rx0 >> 8) & 0xFFU);
  return EFI_SUCCESS;
}

VOID
Sun60iDsiPhyPowerOnLp (
  IN UINTN   PhyBase,
  IN UINT32  Lanes
  )
{
  UINT32  LaneDen;

  LaneDen = (1U << Lanes) - 1U;

  /* Cleanly disable ComboPHY and DISPLL before LP11 bring-up (warm boot safety) */
  Sun60iDsiSetBits32 (PhyBase, PHY_GCTL, 0, 1, 0);
  Sun60iDsiSetBits32 (PhyBase, PHY_PLL_REG1, 22, 1, 0); // hs_gating = 0
  Sun60iDsiSetBits32 (PhyBase, PHY_PLL_REG1, 21, 1, 0); // ls_gating = 0
  Sun60iDsiSetBits32 (PhyBase, PHY_PLL_REG1, 12, 1, 0); // lockdet_en = 0
  MmioWrite32 (PhyBase + PHY_PLL_REG0, 0);              // disable DISPLL
  MmioWrite32 (PhyBase + PHY_PLL_REG2, 0);
  MmioWrite32 (PhyBase + PHY_COMBO_REG0, 0);
  MmioWrite32 (PhyBase + PHY_ANA2, 0);
  MmioWrite32 (PhyBase + PHY_ANA3, 0);
  MicroSecondDelay (20);

  /* A733 (sun60iw2) ComboPHY0 analog & timing presets (BSP sunxi_dsi_combophy.c) */
  MmioWrite32 (PhyBase + PHY_TX_TIME0, 0x0EU | (6U << 16) | (9U << 24));
  MmioWrite32 (PhyBase + PHY_ANA0, 7U | (7U << 4) | (7U << 8) | (7U << 12) | (7U << 16) | (7U << 20));
  MmioWrite32 (
    PhyBase + PHY_ANA4,
    0x1FU | (1U << 5) | (1U << 6) | (2U << 8) | (3U << 12) |
    (4U << 16) | (3U << 20) | (1U << 23) | (4U << 24) |
    (2U << 28) | (1U << 30) | (1U << 31)
    );

  Sun60iDsiSetBits32 (PhyBase, PHY_ANA2, 4, 1, 1);  // enck_cpu
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA2, 1, 1, 1);  // enib
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA3, 18, 1, 1); // enldor
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA3, 25, 1, 1); // enldoc
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA3, 24, 1, 1); // enldod

  MmioWrite32 (PhyBase + PHY_COMBO_REG0, BIT0 | BIT1 | BIT3); // en_cp | en_comboldo | en_mipi
  MmioWrite32 (PhyBase + PHY_COMBO_REG2, 20);
  MicroSecondDelay (5);

  Sun60iDsiSetBits32 (PhyBase, PHY_ANA3, 27, 1, 1);       // envttc
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA3, 28, 4, LaneDen); // envttd
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA3, 26, 1, 1);       // endiv
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA1, 31, 1, 1);       // reg_vttmode
  Sun60iDsiSetBits32 (PhyBase, PHY_ANA2, 24, 4, LaneDen); // enp2s_cpu

  Sun60iDsiSetBits32 (PhyBase, PHY_GCTL, 0, 1, 0);
  Sun60iDsiSetBits32 (PhyBase, PHY_GCTL, 4, 2, Lanes - 1);
  Sun60iDsiSetBits32 (PhyBase, PHY_TX_CTL, 28, 1, 1); // hstx_clk_cont
  MmioWrite32 (PhyBase + PHY_TX_TIME1, 7U | (50U << 8) | (3U << 16) | (10U << 24));
  MmioWrite32 (PhyBase + PHY_TX_TIME2, 30U);
  MmioWrite32 (PhyBase + PHY_TX_TIME3, 0U);
  MmioWrite32 (PhyBase + PHY_TX_TIME4, 3U | (3U << 8));
  Sun60iDsiSetBits32 (PhyBase, PHY_GCTL, 0, 1, 1);
}

EFI_STATUS
Sun60iDsiPhyLockDispll (
  IN UINTN             PhyBase,
  IN CONST DISPLL_CFG  *Pll
  )
{
  UINT32  R0;
  UINT32  Locked;
  UINT32  T;

  MmioWrite32 (PhyBase + PHY_PLL_REG2, 0); // disable SDM
  R0 = (Pll->M1 & 0xFU) |
       ((Pll->M0 & 0x3U) << 4) |
       (1U << 7) |                // ndet
       ((Pll->N & 0xFFU) << 8) |
       (0U << 16) |               // p = 0
       (1U << 20) |               // pll_en
       (1U << 21) |               // en_lvs
       (1U << 22) |               // ldo_en
       (1U << 23) |               // cp36_en
       ((Pll->M3 & 0xFU) << 24) |
       ((Pll->M2 & 0x3U) << 28);
  MmioWrite32 (PhyBase + PHY_PLL_REG0, R0);
  Sun60iDsiSetBits32 (PhyBase, PHY_PLL_REG1, 12, 1, 1); // lockdet_en
  Sun60iDsiSetBits32 (PhyBase, PHY_PLL_REG1, 21, 1, 1); // ls_gating
  Sun60iDsiSetBits32 (PhyBase, PHY_PLL_REG1, 22, 1, 1); // hs_gating
  MmioWrite32 (PhyBase + PHY_PLL_REG0, R0 | BIT31);

  Locked = 0;
  for (T = 0; T < 40000 && Locked < 3; T++) {
    if ((MmioRead32 (PhyBase + PHY_DBG0) & BIT26) != 0) {
      Locked++;
    } else {
      Locked = 0;
    }

    MicroSecondDelay (5);
  }

  MicroSecondDelay (20);
  return (Locked >= 3) ? EFI_SUCCESS : EFI_TIMEOUT;
}

VOID
Sun60iDsiProgramVideo (
  IN UINTN                    DsiBase,
  IN CONST SUN60I_DSI_RESULT  *M
  )
{
  UINT32  Lanes   = M->Lanes;
  UINT32  LaneDen = (1U << Lanes) - 1U;
  UINT32  Bpp     = 24;
  UINT32  Ht      = M->HActive + M->HFrontPorch + M->HSync + M->HBackPorch;
  UINT32  Vt      = M->VActive + M->VFrontPorch + M->VSync + M->VBackPorch;
  UINT32  PixWc   = (M->HActive * Bpp) / 8;
  UINT32  DsiHsa  = (M->HSync * Bpp) / 8 - 10;
  UINT32  DsiHbp  = (M->HBackPorch * Bpp) / 8 - 10;
  UINT32  DsiHfp  = (M->HFrontPorch * Bpp) / 8 - 12;
  UINT32  DsiHblk = ((Ht - M->HSync) * Bpp) / 8 - 10;
  UINT32  DsiVblk = (Lanes == 4) ? 4U : 0U;
  UINT32  TconDrq = (M->HFrontPorch > 20)
                    ? (BIT28 | ((((M->HFrontPorch - 20) * Bpp) / 32) & 0x3FFU))
                    : 0U;

  MmioWrite32 (DsiBase + DSI_GCTL, 0);
  MmioWrite32 (DsiBase + DSI_GINT0, 0);
  MmioWrite32 (DsiBase + DSI_BASIC_CTL0, BIT16 | BIT17); // ECC + CRC
  MmioWrite32 (DsiBase + DSI_BASIC_CTL1, BIT0 | BIT1 | BIT2 | BIT4);
  MmioWrite32 (DsiBase + DSI_TRANS_START, 10);
  MmioWrite32 (DsiBase + DSI_TRANS_ZERO, 0);

  MmioWrite32 (DsiBase + DSI_TCON_DRQ, TconDrq);
  MmioWrite32 (DsiBase + DSI_BASIC_CTL, 0); // Non-burst video mode

  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_LP11,    MakeInstWord (0, 0, 0, 1, LaneDen));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_TBA,     MakeInstWord (1, 0, 0, 0, 1));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_HSC,     MakeInstWord (2, 0, 0, 1, 0));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_HSD,     MakeInstWord (2, 0, 0, 0, LaneDen));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_LPDT,    MakeInstWord (3, 0, 1, 0, 1));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_HSCEXIT, MakeInstWord (4, 0, 0, 1, 0));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_NOP,     MakeInstWord (0, 0, 0, 0, LaneDen));
  MmioWrite32 (DsiBase + DSI_INST_FUNC0 + 4 * INST_DLY,     MakeInstWord (5, 0, 0, 1, LaneDen));

  MmioWrite32 (DsiBase + DSI_LOOP_SEL, (2U << (4 * INST_LP11)) | (3U << (4 * INST_DLY)));
  MmioWrite32 (DsiBase + DSI_LOOP_NUM, 49U | (49U << 16));
  MmioWrite32 (DsiBase + DSI_LOOP_NUM2, 49U | (49U << 16));
  MmioWrite32 (DsiBase + DSI_JUMP_CFG0, 1U | (INST_NOP << 16) | (INST_HSCEXIT << 20));
  MmioWrite32 (DsiBase + DSI_DEBUG_DATA, 0xFFU);

  MmioWrite32 (DsiBase + DSI_PIXEL_CTL0, BIT16 | 8U); // video mode RGB888
  MmioWrite32 (DsiBase + DSI_PIXEL_PH, MakeLongHdr (0, DSI_DT_PIXEL_RGB888, (UINT16)PixWc));
  MmioWrite32 (DsiBase + DSI_PIXEL_PF0, 0xFFFFU);
  MmioWrite32 (DsiBase + DSI_PIXEL_PF1, 0xFFFFFFFFU);

  MmioWrite32 (DsiBase + DSI_SYNC_HSS, MakeShortHdr (0, DSI_DT_HSS, 0, 0));
  MmioWrite32 (DsiBase + DSI_SYNC_HSE, MakeShortHdr (0, DSI_DT_HSE, 0, 0));
  MmioWrite32 (DsiBase + DSI_SYNC_VSS, MakeShortHdr (0, DSI_DT_VSS, 0, 0));
  MmioWrite32 (DsiBase + DSI_SYNC_VSE, MakeShortHdr (0, DSI_DT_VSE, 0, 0));

  MmioWrite32 (DsiBase + DSI_BASIC_SIZE0, (M->VSync & 0xFFFU) | ((M->VBackPorch & 0xFFFU) << 16));
  MmioWrite32 (DsiBase + DSI_BASIC_SIZE1, (M->VActive & 0xFFFU) | ((Vt & 0x1FFFU) << 16));

  MmioWrite32 (DsiBase + DSI_BLK_HSA0, MakeLongHdr (0, DSI_DT_BLK, (UINT16)DsiHsa));
  MmioWrite32 (DsiBase + DSI_BLK_HSA1, (UINT32)DsiCalcCrc16Repeat (0, DsiHsa) << 16);
  MmioWrite32 (DsiBase + DSI_BLK_HBP0, MakeLongHdr (0, DSI_DT_BLK, (UINT16)DsiHbp));
  MmioWrite32 (DsiBase + DSI_BLK_HBP1, (UINT32)DsiCalcCrc16Repeat (0, DsiHbp) << 16);
  MmioWrite32 (DsiBase + DSI_BLK_HFP0, MakeLongHdr (0, DSI_DT_BLK, (UINT16)DsiHfp));
  MmioWrite32 (DsiBase + DSI_BLK_HFP1, (UINT32)DsiCalcCrc16Repeat (0, DsiHfp) << 16);
  MmioWrite32 (DsiBase + DSI_BLK_HBLK0, MakeLongHdr (0, DSI_DT_BLK, (UINT16)DsiHblk));
  MmioWrite32 (DsiBase + DSI_BLK_HBLK1, (UINT32)DsiCalcCrc16Repeat (0, DsiHblk) << 16);
  MmioWrite32 (DsiBase + DSI_BLK_VBLK0, MakeLongHdr (0, DSI_DT_BLK, (UINT16)DsiVblk));
  MmioWrite32 (DsiBase + DSI_BLK_VBLK1, (UINT32)DsiCalcCrc16Repeat (0, DsiVblk) << 16);

  MmioWrite32 (DsiBase + DSI_GCTL, 1U);
}

VOID
Sun60iDsiProgramDe (
  IN UINTN                    DeBase,
  IN CONST SUN60I_DSI_RESULT  *M,
  IN EFI_PHYSICAL_ADDRESS     Fb
  )
{
  UINTN   Ovl  = DeBase + DE_UI0_OVL;
  UINTN   Bld  = DeBase + DE_BLD0;
  UINT32  Size = ((M->VActive - 1U) << 16) | (M->HActive - 1U);

  MmioOr32 (DeBase + DE_RESET, BIT0);
  MmioOr32 (DeBase + DE_CLK, BIT0);
  MmioOr32 (DeBase + DE_MBUS, BIT4 | BIT0);
  MmioWrite32 (DeBase + DE_TCON_MUX, (MmioRead32 (DeBase + DE_TCON_MUX) & ~0xFU) | DE_TCON_LCD0);
  MmioAnd32 (DeBase + DE_UCH2CORE, ~0xFU);
  MmioWrite32 (DeBase + DE_PORT2CHN0, (MmioRead32 (DeBase + DE_PORT2CHN0) & ~0xF00U) | (DE_PORT_UI0 << 8));
  MmioWrite32 (DeBase + DE_BUF_DEPTH0, 0x2000);
  MmioWrite32 (DeBase + DE_RTMX0_CTL, BIT0);
  MmioWrite32 (DeBase + DE_RTMX0_SIZE, Size);
  MmioWrite32 (DeBase + DE_UI0_TFBD, 0); // Disable any residual OS TFBC compression on warm boot

  MmioWrite32 (Ovl + 0x04, Size);
  MmioWrite32 (Ovl + 0x08, 0);
  MmioWrite32 (Ovl + 0x0C, M->HActive * 4);
  MmioWrite32 (Ovl + 0x10, (UINT32)Fb);
  MmioWrite32 (Ovl + 0x14, 0);
  MmioWrite32 (Ovl + 0x80, (UINT32)RShiftU64 (Fb, 32) & 0xFFU);
  MmioWrite32 (Ovl + 0x84, 0);
  MmioWrite32 (Ovl + 0x88, Size);
  MmioWrite32 (Ovl + 0xF0, 0);
  MmioWrite32 (Ovl + 0xF8, 0);
  MmioWrite32 (Ovl + 0x20, 0);
  MmioWrite32 (Ovl + 0x40, 0);
  MmioWrite32 (Ovl + 0x60, 0);
  MmioWrite32 (Ovl + 0x00, 0xFF000000U | (DE_FMT_XRGB8888 << 8) | (1U << 1) | BIT0);

  MmioWrite32 (Bld + 0x04, 0xFF000000U);
  MmioWrite32 (Bld + 0x08, Size);
  MmioWrite32 (Bld + 0x0C, 0);
  MmioWrite32 (Bld + 0x80, 2);
  MmioWrite32 (Bld + 0x84, 0);
  MmioWrite32 (Bld + 0x88, 0);
  MmioWrite32 (Bld + 0x8C, Size);
  MmioWrite32 (Bld + 0x90, 0x03010301U);
  MmioWrite32 (Bld + 0xFC, 0);
  MmioWrite32 (Bld + 0x00, BIT8 | BIT0);
}

VOID
Sun60iDsiProgramTconLcd0 (
  IN UINTN                    Vo0Base,
  IN UINTN                    TconBase,
  IN CONST SUN60I_DSI_RESULT  *M
  )
{
  UINT32  Ht         = M->HActive + M->HFrontPorch + M->HSync + M->HBackPorch;
  UINT32  Vt         = M->VActive + M->VFrontPorch + M->VSync + M->VBackPorch;
  UINT32  DsiDiv     = 24 / M->Lanes;
  UINT32  DelayLine  = (M->VBackPorch > 3) ? 3 : M->VBackPorch;
  UINT32  Sdelay     = (DelayLine * Ht) / 8;
  UINT32  StartDelay = (Sdelay > 0) ? (Sdelay - 1) : 0;
  UINT32  SpaceRaw   = (Ht * 24) / (DsiDiv * 4);
  UINT32  BlockSpace = (SpaceRaw > (M->HActive + 40)) ? (SpaceRaw - M->HActive - 40) : 0;
  UINT32  SafePeriod = (UINT32)DivU64x32 (MultU64x32 (M->PixelClockHz, 15), 1000000);

  Sun60iDsiSetBits32 (Vo0Base, VO0_DSI_SRC_SEL, 0, 1, 0); // DSI0 <- TCON-LCD0
  Sun60iDsiSetBits32 (Vo0Base, VO0_CLK_SRC, 0, 1, 1);     // lcd0_clk_src = DISPLL
  Sun60iDsiSetBits32 (Vo0Base, VO0_CLK_SRC, 4, 1, 1);     // combo_phy0_clk_src = DISPLL
  Sun60iDsiSetBits32 (Vo0Base, VO0_CLK_GATE, 16, 1, 1);   // dsi0_clk_gate

  Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 31, 1, 0);
  Sun60iDsiSetBits32 (TconBase, LCD_GCTL, 31, 1, 0);
  MmioWrite32 (TconBase + LCD_GINT0, 0);
  Sun60iDsiSetBits32 (TconBase, LCD_GCTL, 31, 1, 1);

  MmioWrite32 (TconBase + LCD_BASIC0, ((M->HActive - 1U) << 16) | (M->VActive - 1U));
  MmioWrite32 (TconBase + LCD_BASIC1, ((Ht - 1U) << 16) | (M->HBackPorch + M->HSync - 1U));
  MmioWrite32 (TconBase + LCD_BASIC2, ((Vt * 2U) << 16) | (M->VBackPorch + M->VSync - 1U));
  MmioWrite32 (TconBase + LCD_BASIC3, ((M->HSync - 1U) << 16) | (M->VSync - 1U));

  Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 24, 2, 1); // tcon0_if = CPU/DSI
  Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 4, 5, 2);  // start_delay = 2
  Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 0, 3, 0);  // src_sel = DE
  MmioWrite32 (TconBase + LCD_CPU_CTL, (1U << 28));       // cpu_mode = MODE_DSI (clears BIST bit3)
  MmioWrite32 (TconBase + LCD_CPU_TRI0, (M->HActive - 1U) | (BlockSpace << 16));
  MmioWrite32 (TconBase + LCD_CPU_TRI1, M->VActive - 1U);
  MmioWrite32 (TconBase + LCD_CPU_TRI2, 10U | (StartDelay << 16));
  Sun60iDsiSetBits32 (TconBase, LCD_CPU_CTL, 2, 1, 1);    // trigger_fifo_en (bit 2)
  Sun60iDsiSetBits32 (TconBase, LCD_CPU_CTL, 0, 1, 1);    // trigger_en (bit 0)
  Sun60iDsiSetBits32 (TconBase, LCD_CPU_CTL, 16, 1, 1);   // flush (bit 16)

  MmioWrite32 (TconBase + LCD_VOLUME_CTL, 3U | ((SafePeriod & 0x1FFFU) << 16));
  MmioWrite32 (TconBase + LCD_IO_TRI, 0);
  MmioWrite32 (TconBase + LCD_DCLK, (0xFU << 28) | 1U); // dclk_en=0xF, div=1
  Sun60iDsiSetBits32 (TconBase, LCD_TCON0_CTL, 31, 1, 1);
  MicroSecondDelay (100 * 1000);                        // BSP tcon_dsi_open settle delay
}
