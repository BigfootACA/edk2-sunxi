/** @file
  Allwinner sun60i (A733) MIPI-DSI0 internal register definitions, helper
  prototypes, and panel initialization tables.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUN60I_DSI_REGS_H_
#define SUN60I_DSI_REGS_H_

#include <Uefi.h>
#include "Sun60iDsi.h"

#define SUN60I_DSI_FB_RESERVE_BYTES  SIZE_64MB

/* DE 3.5.2 display 0 offsets */
#define DE_RESET        0x8000
#define DE_CLK          0x8004
#define DE_MBUS         0x8008
#define DE_TCON_MUX     0x8010
#define DE_UCH2CORE     0x802C
#define DE_PORT2CHN0    0x8030
#define DE_BUF_DEPTH0   0x8050
#define DE_RTMX0_CTL    0x8100
#define DE_RTMX0_SIZE   0x8108
#define DE_UI0_OVL      0x1C1000
#define DE_UI0_TFBD     0x1C5400
#define DE_BLD0         0x281000
#define DE_TCON_LCD0    0
#define DE_PORT_UI0     8
#define DE_FMT_XRGB8888 0x04

/* VO0 TCON-TOP0 (0x05500000) */
#define VO0_DSI_SRC_SEL 0x04
#define VO0_CLK_SRC     0x0C
#define VO0_CLK_GATE    0x20

/* TCON-LCD0 (0x05501000) */
#define LCD_GCTL        0x00
#define LCD_GINT0       0x04
#define LCD_TCON0_CTL   0x40
#define LCD_DCLK        0x44
#define LCD_BASIC0      0x48
#define LCD_BASIC1      0x4C
#define LCD_BASIC2      0x50
#define LCD_BASIC3      0x54
#define LCD_CPU_CTL     0x60
#define LCD_IO_TRI      0x8C
#define LCD_DEBUG       0xFC
#define LCD_CPU_TRI0    0x160
#define LCD_CPU_TRI1    0x164
#define LCD_CPU_TRI2    0x168
#define LCD_VOLUME_CTL  0x1F0

/* DSI0 v1 controller (0x05506000) */
#define DSI_GCTL        0x00
#define DSI_GINT0       0x04
#define DSI_BASIC_CTL   0x0C
#define DSI_BASIC_CTL0  0x10
#define DSI_BASIC_CTL1  0x14
#define DSI_BASIC_SIZE0 0x18
#define DSI_BASIC_SIZE1 0x1C
#define DSI_INST_FUNC0  0x20
#define DSI_LOOP_SEL    0x40
#define DSI_LOOP_NUM    0x44
#define DSI_JUMP_SEL    0x48
#define DSI_JUMP_CFG0   0x4C
#define DSI_LOOP_NUM2   0x54
#define DSI_TRANS_START 0x60
#define DSI_TRANS_ZERO  0x78
#define DSI_TCON_DRQ    0x7C
#define DSI_PIXEL_CTL0  0x80
#define DSI_PIXEL_PH    0x90
#define DSI_PIXEL_PF0   0x98
#define DSI_PIXEL_PF1   0x9C
#define DSI_SYNC_HSS    0xB0
#define DSI_SYNC_HSE    0xB4
#define DSI_SYNC_VSS    0xB8
#define DSI_SYNC_VSE    0xBC
#define DSI_BLK_HSA0    0xC0
#define DSI_BLK_HSA1    0xC4
#define DSI_BLK_HBP0    0xC8
#define DSI_BLK_HBP1    0xCC
#define DSI_BLK_HFP0    0xD0
#define DSI_BLK_HFP1    0xD4
#define DSI_BLK_HBLK0   0xE0
#define DSI_BLK_HBLK1   0xE4
#define DSI_BLK_VBLK0   0xE8
#define DSI_BLK_VBLK1   0xEC
#define DSI_CMD_CTL     0x200
#define DSI_CMD_RX0     0x240
#define DSI_DEBUG_VID0  0x2E0
#define DSI_DEBUG_INST  0x2F0
#define DSI_DEBUG_DATA  0x2F8
#define DSI_CMD_TX      0x300

/* DSI0 ComboPHY0 (0x05507000) */
#define PHY_GCTL        0x00
#define PHY_TX_CTL      0x04
#define PHY_TX_TIME0    0x10
#define PHY_TX_TIME1    0x14
#define PHY_TX_TIME2    0x18
#define PHY_TX_TIME3    0x1C
#define PHY_TX_TIME4    0x20
#define PHY_ANA0        0x4C
#define PHY_ANA1        0x50
#define PHY_ANA2        0x54
#define PHY_ANA3        0x58
#define PHY_ANA4        0x5C
#define PHY_DBG0        0xE0
#define PHY_PLL_REG0    0x104
#define PHY_PLL_REG1    0x108
#define PHY_PLL_REG2    0x10C
#define PHY_COMBO_REG0  0x110
#define PHY_COMBO_REG1  0x114
#define PHY_COMBO_REG2  0x118

/* DSI instruction IDs */
#define INST_LP11       0
#define INST_TBA        1
#define INST_HSC        2
#define INST_HSD        3
#define INST_LPDT       4
#define INST_HSCEXIT    5
#define INST_NOP        6
#define INST_DLY        7
#define INST_END        15

/* MIPI DSI data types */
#define DSI_DT_VSS          0x01
#define DSI_DT_VSE          0x11
#define DSI_DT_HSS          0x21
#define DSI_DT_HSE          0x31
#define DSI_DT_BLK          0x19
#define DSI_DT_PIXEL_RGB888 0x3E
#define DSI_DT_DCS_WR_0P    0x05
#define DSI_DT_DCS_WR_1P    0x15
#define DSI_DT_DCS_RD_0P    0x06
#define DSI_DT_GEN_WR_LONG  0x29
#define DSI_DT_DCS_WR_LONG  0x39
#define DSI_DT_MAX_RET_SIZE 0x37

/* PWM0 (allwinner,sunxi-pwm-v203) for backlight on PD22 (pwm0_4) */
#define PWM_PCCR(Pair)      (0x20 + (Pair) * 4)
#define PWM_PCGR            0x40
#define PWM_PER             0x80
#define PWM_PCR(Ch)         (0x100 + (Ch) * 0x40)
#define PWM_PPR(Ch)         (0x104 + (Ch) * 0x40)
#define PWM_PCR_ACT_HIGH    BIT8
#define PWM_PCR_PERIOD_BUSY BIT11

typedef struct {
  UINT32  N;
  UINT32  M0;
  UINT32  M1;
  UINT32  M2;
  UINT32  M3;
  UINT32  VcoHz;
  UINT32  HsHz;
  UINT32  LsHz;
} DISPLL_CFG;

typedef struct {
  UINT8  Reg;
  UINT8  Val;
} DCS_REG_PAIR;

VOID
Sun60iDsiSetBits32 (
  IN UINTN   Base,
  IN UINT32  Off,
  IN UINT32  Shift,
  IN UINT32  Width,
  IN UINT32  Val
  );

BOOLEAN
Sun60iDsiCalcDispll (
  IN  UINT32      RefHz,
  IN  UINT32      PixelClkHz,
  IN  UINT32      Lanes,
  OUT DISPLL_CFG  *Out
  );

VOID
Sun60iDsiStartInst (
  IN UINTN   DsiBase,
  IN UINT32  JumpSel
  );

EFI_STATUS
Sun60iDsiEnterLp11 (
  IN UINTN  DsiBase
  );

EFI_STATUS
Sun60iDsiSendLpShort (
  IN UINTN  DsiBase,
  IN UINT8  Dt,
  IN UINT8  D0,
  IN UINT8  D1
  );

EFI_STATUS
Sun60iDsiSendLpLong (
  IN UINTN        DsiBase,
  IN UINT8        Dt,
  IN CONST UINT8  *Payload,
  IN UINT16       Length
  );

EFI_STATUS
Sun60iDsiReadDcs1 (
  IN  UINTN  DsiBase,
  IN  UINT8  Cmd,
  OUT UINT8  *OutVal
  );

VOID
Sun60iDsiPhyPowerOnLp (
  IN UINTN   PhyBase,
  IN UINT32  Lanes
  );

EFI_STATUS
Sun60iDsiPhyLockDispll (
  IN UINTN             PhyBase,
  IN CONST DISPLL_CFG  *Pll
  );

VOID
Sun60iDsiProgramVideo (
  IN UINTN                    DsiBase,
  IN CONST SUN60I_DSI_RESULT  *M
  );

VOID
Sun60iDsiProgramDe (
  IN UINTN                    DeBase,
  IN CONST SUN60I_DSI_RESULT  *M,
  IN EFI_PHYSICAL_ADDRESS     Fb
  );

VOID
Sun60iDsiProgramTconLcd0 (
  IN UINTN                    Vo0Base,
  IN UINTN                    TconBase,
  IN CONST SUN60I_DSI_RESULT  *M
  );

#endif // SUN60I_DSI_REGS_H_
