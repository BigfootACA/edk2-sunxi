/** @file
  sun60i SerDes sub-system (two Cadence combo PHYs) as a device tree PHY
  provider: combo0-usb-phy (USB 3.1) and combo1-pcie-phy. The PHY is
  chosen by the referenced child's name. Sequence from the vendor BSP
  sunxi-cadence-combophy.c.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Combo0UsbDp.h"

//
// Sub-system top ("reg" 0)
//
#define SUBSYS_PCIE_BGR              0x0004
#define   SUBSYS_PCIE_CLOCKS           (BIT18 | BIT17 | BIT16)   // slave AXI, master AXI, AHB
#define SUBSYS_USB3P1_BGR            0x0008
#define   USB3P1_ACLK_EN               BIT17
#define   USB3P1_HCLK_EN               BIT16
#define   USB3P1_ONLY_PIPE_CLK_SEL     BIT20    // 1: PIPE clock from the CCU (USB 2.0 only)
#define   USB3P1_USB2P0_PHY_RSTN       BIT4

//
// Combo top ("reg" 1)
//
#define DP_RAWS_TXDW_CONV_CTRL       0x0004
#define   DP_PHY_CFG_DATA_EN           BIT0
#define   DP_PHY_CFG_LN_EN_MASK        (0xFU << 4)
#define   DP_PHY_CFG_LN_RSTN_MASK      (0xFU << 8)
#define USB3P1_PIPE_CLK_MAP_CTRL     0x0100
#define USB3P1_PIPE_RXD_MAP_CTRL     0x0104
#define   USB3P1_MAP_MASK              0xFU     // 0: PHY0 lanes, 1: PHY1 lane 0
#define SUBSYS_TOP_VER               0x1FFC
#define SUBSYS_DBG_CTL               0x00F0
#define SUBSYS_COMB1_PIPE            0x0C44   // combo top: combo PHY1 PIPE owner
#define   SUBSYS_COMB1_PIPE_PCIE       0x1
#define   COMBO1_REFCLK_AUTO_GATE_DIS  BIT29

//
// Combo PHY0 pin control ("reg" 0 of combo-phy0)
//
#define COMB0_LINK_CTRL0             0x0000
#define   PHY0_TYPEC_CONN_DIR          BIT12    // 1: flipped plug
#define   PHY0_DP_LINK_RESET_N_SOFT    BIT8
#define   PHY0_PIPE_LINK_RESET_N_SOFT  BIT4
#define   PHY0_RESET_N                 BIT0
#define COMB0_LINK_CTRL1             0x0004
#define   PHY0_PLL1_REFCLK_SEL         BIT24
#define   PHY0_PLL0_REFCLK_SEL         BIT20
#define   PHY0_REFCLK_DIG_SEL          BIT0
#define COMB0_LINK_CTRL2             0x0008
#define   PHY0_IDDQ_EN_SEL             BIT1
#define   PHY0_IDDQ_EN_SOFT            BIT0
#define COMB0_LINK_CTRL3             0x000C
#define   PHY0_POWER_STATE_REQ_MASK    (0x3FU << 4)
#define   PHY0_POWER_STATE_REQ(n)      (((n) & 0x3F) << 4)
#define   PHY0_XCVR_PLLCLK_EN          BIT0
#define COMB0_LINK_STUS0             0x0900
#define   PHY0_PMA_CMN_READY           BIT0

#define SERDES_CLK_HZ    100000000
#define PIPE_CCU_CLK_HZ  120000000              // PERI0_480M / 4

typedef struct {
  FDT_PHY_PROTOCOL    Phy;
  CONST VOID          *Fdt;
  CHAR8               Path[96];
  UINTN               Subsys;           // sub-system top
  UINTN               Combo;            // combo top
  UINTN               Combo0Top;        // combo-phy0 pin control
  UINTN               Combo0Phy;        // combo-phy0 Cadence registers (16-bit, index << 1)
  BOOLEAN             Reverse;          // Type-C plug flipped (USB on lanes 2/3)
  UINTN               Combo1Top;        // combo-phy1 pin control
  UINTN               Combo1Phy;        // combo-phy1 Cadence registers
  BOOLEAN             UdpSupported;     // USB and DP on combo0 at once
  BOOLEAN             SubsysOn;
  BOOLEAN             Combo0UsbOn;
} SUN60I_COMBOPHY;

#define COMBOPHY_FROM_PHY(a)  BASE_CR (a, SUN60I_COMBOPHY, Phy)

STATIC
VOID
PhyWrite16 (
  IN SUN60I_COMBOPHY  *Cphy,
  IN UINT32           Index,
  IN UINT16           Value
  )
{
  MmioWrite16 (Cphy->Combo0Phy + (Index << 1), Value);
}

STATIC
BOOLEAN
WaitSet (
  IN UINTN   Reg,
  IN UINT32  Mask,
  IN UINTN   Polls,
  IN UINTN   StepUs
  )
{
  while ((MmioRead32 (Reg) & Mask) == 0) {
    if (Polls-- == 0) {
      return FALSE;
    }

    MicroSecondDelay (StepUs);
  }

  return TRUE;
}

/**
  combo0_configure_usb_dp: IDDQ off, then the generated register table for
  the orientation, with its two pin control steps.
**/
STATIC
VOID
Combo0UsbDpConfigure (
  IN SUN60I_COMBOPHY  *Cphy,
  IN BOOLEAN          Reverse
  )
{
  CONST SUNXI_PHY_WRITE  *Table;
  UINTN                  Count;
  UINTN                  Index;

  Table = Reverse ? mCombo0UsbDpReverse : mCombo0UsbDpNormal;
  Count = Reverse ? ARRAY_SIZE (mCombo0UsbDpReverse) : ARRAY_SIZE (mCombo0UsbDpNormal);
  MmioAnd32 (Cphy->Combo0Top + COMB0_LINK_CTRL2, ~(PHY0_IDDQ_EN_SEL | PHY0_IDDQ_EN_SOFT));
  for (Index = 0; Index < Count; Index++) {
    if (Table[Index].Index != 0xFFFF) {
      PhyWrite16 (Cphy, Table[Index].Index, Table[Index].Value);
    } else if (Table[Index].Value == PHY_STEP_CTRL1) {
      MmioWrite32 (Cphy->Combo0Top + COMB0_LINK_CTRL1, 0x01100001);
    } else if (Reverse) {
      MmioOr32 (Cphy->Combo0Top + COMB0_LINK_CTRL0, PHY0_TYPEC_CONN_DIR);
    } else {
      MmioAnd32 (Cphy->Combo0Top + COMB0_LINK_CTRL0, ~PHY0_TYPEC_CONN_DIR);
    }
  }
}

//
// Combo PHY1 PCIe start-up (vendor BSP sunxi_cadence_phy_combo1_pcie_init /
// sunxi_cadence_phy_pcie_phy_init). It also sets up the SerDes PLLs combo
// PHY0 runs from: in the vendor Linux the PCIe driver runs it, and combo
// PHY0's PMA only comes up after it (found by comparing register dumps).
// Writes to the Cadence PHY, byte offsets.
//
typedef struct {
  UINT32    Offset;
  UINT16    Value;
} PHY_WRITE;

STATIC CONST PHY_WRITE  mPcieInit1[] = {
  { 0x44,    0x1a   }, { 0x54,    0x34   }, { 0x58,    0xda   }, { 0x64,    0x34   }, { 0x68,    0xda   },
  { 0xc8,    0x82   }, { 0xca,    0x82   }, { 0xe8,    0x1a   }, { 0x208,   0x20   }, { 0x20a,   0x7    },
  { 0x218,   0x20   }, { 0x21a,   0x7    }, { 0x228,   0x30c  }, { 0x22a,   0x7    }, { 0x248,   0x7    },
  { 0x24a,   0x3    }, { 0x24c,   0xf    }, { 0x250,   0x132  }, { 0x8180,  0x208  }, { 0x8184,  0x9c   },
  { 0x10088, 0x1a   }, { 0x1008a, 0x82   }, { 0x10098, 0x1a   }, { 0x1009a, 0x82   }, { 0x8246,  0xa28  },
};

STATIC CONST PHY_WRITE  mPcieInit2[] = {
  { 0x128,   0x4    }, { 0x148,   0x4    }, { 0x1a8,   0x4    }, { 0x348,   0x509  }, { 0x368,   0x509  },
  { 0x388,   0x509  }, { 0x34a,   0xf00  }, { 0x36a,   0xf00  }, { 0x38a,   0xf00  }, { 0x34c,   0xf08  },
  { 0x36c,   0xf08  }, { 0x38c,   0xf08  }, { 0x120,   0x180  }, { 0x140,   0x133  }, { 0x1a0,   0x133  },
  { 0x122,   0x9d8a }, { 0x142,   0xb13b }, { 0x1a2,   0xb13b }, { 0x124,   0x2    }, { 0x144,   0x2    },
  { 0x1a4,   0x2    }, { 0x126,   0x102  }, { 0x146,   0xce   }, { 0x1a6,   0xce   }, { 0x340,   0x22   },
  { 0x360,   0x22   }, { 0x380,   0x22   }, { 0x130,   0x1    }, { 0x150,   0x1    }, { 0x1b0,   0x1    },
  { 0x132,   0x45f  }, { 0x152,   0x2f0  }, { 0x1b2,   0x399  }, { 0x134,   0x6b   }, { 0x154,   0x68   },
  { 0x1b4,   0x68   }, { 0x136,   0x4    }, { 0x156,   0x4    }, { 0x1b6,   0x4    }, { 0x108,   0x104  },
  { 0x188,   0x104  }, { 0x10a,   0x5    }, { 0x18a,   0x5    }, { 0x10c,   0x337  }, { 0x18c,   0x337  },
  { 0x110,   0x3dbe }, { 0x190,   0x3dbe }, { 0x104,   0x3    }, { 0x184,   0x3    }, { 0x138,   0x14   },
  { 0x1b8,   0x14   }, { 0x13c,   0x192  }, { 0x1bc,   0x192  }, { 0x13e,   0x6    }, { 0x1be,   0x6    },
  { 0x103c0, 0x0    }, { 0x102e2, 0x19   }, { 0x102e4, 0x19   }, { 0x103fe, 0x1    },
};

STATIC
VOID
PhyWriteTable (
  IN UINTN            Phy,
  IN CONST PHY_WRITE  *Table,
  IN UINTN            Count
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    MmioWrite16 (Phy + Table[Index].Offset, Table[Index].Value);
  }
}

/**
  Combo PHY1 in PCIe mode, PIPE to PCIe. Phy: the Cadence register window
  the sequence programs.
**/
STATIC
VOID
Combo1PcieOn (
  IN SUN60I_COMBOPHY  *Cphy,
  IN UINTN            Phy
  )
{
  STATIC CONST UINT32  RmwOffsets[] = { 0x98, 0xa8, 0xd8 };
  UINTN                Top;
  UINTN                Index;
  BOOLEAN              Ready;

  Top = Cphy->Combo1Top;
  MmioOr32 (Cphy->Subsys + SUBSYS_PCIE_BGR, SUBSYS_PCIE_CLOCKS);
  MmioOr32 (Cphy->Subsys + SUBSYS_DBG_CTL, COMBO1_REFCLK_AUTO_GATE_DIS);
  MmioWrite32 (Cphy->Combo + SUBSYS_COMB1_PIPE, SUBSYS_COMB1_PIPE_PCIE);

  MmioWrite32 (Top + 0x4, 0x01100001);
  PhyWriteTable (Phy, mPcieInit1, ARRAY_SIZE (mPcieInit1));
  MmioAnd32 (Top + 0x100, ~(UINT32)0x30);
  PhyWriteTable (Phy, mPcieInit2, ARRAY_SIZE (mPcieInit2));
  for (Index = 0; Index < ARRAY_SIZE (RmwOffsets); Index++) {
    MmioWrite32 (Phy + RmwOffsets[Index], (MmioRead32 (Phy + RmwOffsets[Index]) & ~(UINT32)0x3) | 0x2);
  }

  MmioOr32 (Top, BIT0);
  MmioOr32 (Top + 0x100, BIT0);
  Ready = WaitSet (Top + 0x900, BIT0, 1000, 100);

  MmioWrite16 (Phy + 0xa0, 0x270);
  MmioWrite16 (Phy + 0x98, (UINT16)(MmioRead16 (Phy + 0x98) | BIT4));
  MmioWrite16 (Phy + 0x18000, (UINT16)(MmioRead16 (Phy + 0x18000) | BIT0));
  MmioOr32 (Top + 0x4, BIT28);
  DEBUG ((
    Ready ? DEBUG_INFO : DEBUG_WARN,
    "%a: combo1 PCIe PHY (regs 0x%lx) %a (STUS0 0x%x)\n",
    __func__,
    (UINT64)Phy,
    Ready ? "ready" : "PMA not ready",
    MmioRead32 (Top + 0x900)
    ));
}

/**
  Sub-system power-up (serdes_init): supplies, clocks, reset (FdtDeviceEnable)
  and the USB 3.1 bus clocks.
**/
STATIC
EFI_STATUS
SubsysOn (
  IN SUN60I_COMBOPHY  *Cphy
  )
{
  INT32       Node;
  EFI_STATUS  Status;

  if (Cphy->SubsysOn) {
    return EFI_SUCCESS;
  }

  Node   = FdtPathOffset (Cphy->Fdt, Cphy->Path);
  Status = FdtDeviceSetClockRate (Cphy->Fdt, Node, "serdes-clk", SERDES_CLK_HZ);
  FdtDeviceSetClockRate (Cphy->Fdt, Node, "usb3-pipe-ccu", PIPE_CCU_CLK_HZ);    // optional
  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceEnable (Cphy->Fdt, Node);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: %r\n", __func__, Cphy->Path, Status));
    return Status;
  }

  MmioOr32 (Cphy->Subsys + SUBSYS_USB3P1_BGR, USB3P1_ACLK_EN | USB3P1_HCLK_EN);

  //
  // Combo PHY1 PCIe start-up first, as in the vendor Linux (its PCIe driver)
  // where combo PHY0 USB then works. The PHY1 PMA only comes up with the
  // PCIe controller's clocks running and resets released: the DT gives them
  // to this node (FdtDeviceEnable above).
  //
  if (Cphy->Combo1Top != 0) {
    Combo1PcieOn (Cphy, Cphy->Combo1Phy);
  }

  Cphy->SubsysOn = TRUE;
  DEBUG ((DEBUG_INFO, "%a: %a: sub-system v%x\n", __func__, Cphy->Path, MmioRead32 (Cphy->Combo + SUBSYS_TOP_VER) >> 8));
  return EFI_SUCCESS;
}

/**
  combo0_usb_phy_init: out of IDDQ, PIPE clock / RX data from PHY0, the
  vendor register settings, then reset release and PLL / power state
  handshakes.
**/
STATIC
EFI_STATUS
Combo0UsbOn (
  IN SUN60I_COMBOPHY  *Cphy
  )
{
  UINTN    Top;
  BOOLEAN  Ready;

  Top = Cphy->Combo0Top;
  MmioOr32 (Cphy->Subsys + SUBSYS_USB3P1_BGR, USB3P1_USB2P0_PHY_RSTN);

  // combo0_usb_pwr_set (off = leave IDDQ)
  MmioAnd32 (Top + COMB0_LINK_CTRL2, ~(PHY0_IDDQ_EN_SEL | PHY0_IDDQ_EN_SOFT));

  // combo0_usb_clk_set
  MmioOr32 (Top + COMB0_LINK_CTRL1, PHY0_PLL1_REFCLK_SEL | PHY0_PLL0_REFCLK_SEL | PHY0_REFCLK_DIG_SEL);
  MmioAnd32 (Cphy->Combo + USB3P1_PIPE_CLK_MAP_CTRL, ~USB3P1_MAP_MASK);
  MmioAnd32 (Cphy->Combo + USB3P1_PIPE_RXD_MAP_CTRL, ~USB3P1_MAP_MASK);

  //
  // combo0_usb_param_config: with USB and DP sharing combo PHY0 ("udp"),
  // the full configuration incl. the PLLs (combo0_configure_usb_dp); it
  // depends on the plug orientation (USB on lanes 0/1 or 2/3).
  //
  if (Cphy->UdpSupported) {
    Combo0UsbDpConfigure (Cphy, Cphy->Reverse);
  } else {
    PhyWrite16 (Cphy, 0xE003, 0x0001);
    PhyWrite16 (Cphy, 0x0103, 0x007F);
    PhyWrite16 (Cphy, 0x010B, 0x007F);
  }

  // combo0_usb_phy_reset (enable)
  MmioAnd32 (Top + COMB0_LINK_CTRL0, ~PHY0_RESET_N);
  MicroSecondDelay (1000);
  MmioOr32 (Top + COMB0_LINK_CTRL0, PHY0_RESET_N);
  MmioOr32 (Cphy->Combo + DP_RAWS_TXDW_CONV_CTRL, DP_PHY_CFG_DATA_EN | DP_PHY_CFG_LN_EN_MASK | DP_PHY_CFG_LN_RSTN_MASK);
  WaitSet (Top + COMB0_LINK_CTRL0, PHY0_RESET_N, 1000, 1);
  MicroSecondDelay (1000);

  MmioOr32 (Top + COMB0_LINK_CTRL0, PHY0_PIPE_LINK_RESET_N_SOFT);
  MmioOr32 (Top + COMB0_LINK_CTRL3, PHY0_XCVR_PLLCLK_EN);
  if (!WaitSet (Top + COMB0_LINK_CTRL3, PHY0_XCVR_PLLCLK_EN, 1000, 1)) {
    DEBUG ((DEBUG_WARN, "%a: PLL clock enable timeout\n", __func__));
  }

  MmioOr32 (Top + COMB0_LINK_CTRL3, PHY0_POWER_STATE_REQ (1));
  MmioOr32 (Top + COMB0_LINK_CTRL0, PHY0_DP_LINK_RESET_N_SOFT);

  Ready = (MmioRead32 (Top + COMB0_LINK_STUS0) & PHY0_PMA_CMN_READY) != 0;
  if (!Ready) {
    MicroSecondDelay (10 * 1000);
    MmioWrite16 (
      Cphy->Combo0Phy + (0xC008 << 1),
      (UINT16)(MmioRead16 (Cphy->Combo0Phy + (0xC008 << 1)) & ~(0xF << 8))
      );
    Ready = WaitSet (Top + COMB0_LINK_STUS0, PHY0_PMA_CMN_READY, 10000, 5);
  }

  //
  // The vendor driver only warns; the DWC3 cannot leave reset without a
  // PIPE clock though: without the PHY, take it from the CCU ("USB 2.0
  // independent working scene", UM 18.2.6.2) and tell the consumer.
  //
  if (Ready) {
    MmioAnd32 (Cphy->Subsys + SUBSYS_USB3P1_BGR, ~USB3P1_ONLY_PIPE_CLK_SEL);
  } else {
    MmioOr32 (Cphy->Subsys + SUBSYS_USB3P1_BGR, USB3P1_ONLY_PIPE_CLK_SEL);
  }

  DEBUG ((
    Ready ? DEBUG_INFO : DEBUG_WARN,
    "%a: combo0 USB 3.1 PHY %a (CTRL0 0x%x CTRL1 0x%x CTRL2 0x%x CTRL3 0x%x STUS0 0x%x)\n",
    __func__,
    Ready ? "ready" : "PMA not ready",
    MmioRead32 (Top + COMB0_LINK_CTRL0),
    MmioRead32 (Top + COMB0_LINK_CTRL1),
    MmioRead32 (Top + COMB0_LINK_CTRL2),
    MmioRead32 (Top + COMB0_LINK_CTRL3),
    MmioRead32 (Top + COMB0_LINK_STUS0)
    ));
  return Ready ? EFI_SUCCESS : EFI_NOT_READY;
}

STATIC
VOID
Combo0UsbOff (
  IN SUN60I_COMBOPHY  *Cphy
  )
{
  UINTN  Top;

  Top = Cphy->Combo0Top;
  MmioOr32 (Cphy->Combo + USB3P1_PIPE_CLK_MAP_CTRL, USB3P1_MAP_MASK);
  MmioOr32 (Cphy->Combo + USB3P1_PIPE_RXD_MAP_CTRL, USB3P1_MAP_MASK);
  MmioAnd32 (Top + COMB0_LINK_CTRL1, ~(PHY0_PLL1_REFCLK_SEL | PHY0_PLL0_REFCLK_SEL | PHY0_REFCLK_DIG_SEL));
  MmioAnd32 (Top + COMB0_LINK_CTRL0, ~(PHY0_PIPE_LINK_RESET_N_SOFT | PHY0_DP_LINK_RESET_N_SOFT));
  MmioAnd32 (Top + COMB0_LINK_CTRL3, ~(PHY0_XCVR_PLLCLK_EN | PHY0_POWER_STATE_REQ_MASK));
  MmioOr32 (Top + COMB0_LINK_CTRL2, PHY0_IDDQ_EN_SEL | PHY0_IDDQ_EN_SOFT);
}

/**
  Type-C orientation of combo PHY0 USB; a running PHY is re-initialised.
**/
STATIC
EFI_STATUS
EFIAPI
ComboPhySetMode (
  IN FDT_PHY_PROTOCOL  *This,
  IN UINT32            PhyPhandle,
  IN CONST UINT32      *Cells,
  IN UINT32            CellCount,
  IN UINT32            Mode
  )
{
  SUN60I_COMBOPHY  *Cphy;
  BOOLEAN          Reverse;

  Cphy    = COMBOPHY_FROM_PHY (This);
  Reverse = (Mode & FDT_PHY_MODE_TYPEC_REVERSE) != 0;
  if (Reverse == Cphy->Reverse) {
    return EFI_SUCCESS;
  }

  Cphy->Reverse = Reverse;
  if (!Cphy->Combo0UsbOn) {
    return EFI_SUCCESS;
  }

  Combo0UsbOff (Cphy);
  return Combo0UsbOn (Cphy);
}

STATIC
EFI_STATUS
EFIAPI
ComboPhyPower (
  IN FDT_PHY_PROTOCOL  *This,
  IN UINT32            PhyPhandle,
  IN CONST UINT32      *Cells,
  IN UINT32            CellCount,
  IN BOOLEAN           On
  )
{
  SUN60I_COMBOPHY  *Cphy;
  INT32            Node;
  CONST CHAR8      *Name;
  EFI_STATUS       Status;

  Cphy = COMBOPHY_FROM_PHY (This);
  Node = FdtNodeOffsetByPhandle (Cphy->Fdt, PhyPhandle);
  Name = (Node >= 0) ? FdtGetName ((VOID *)Cphy->Fdt, Node, NULL) : NULL;

  //
  // Combo PHY1 PCIe (the PCIe root complex's "pcie-phy"): started with the
  // sub-system (SubsysOn), as the vendor driver does; nothing per consumer.
  //
  if ((Name != NULL) && (AsciiStrCmp (Name, "combo1-pcie-phy") == 0)) {
    if (Cphy->Combo1Top == 0) {
      return EFI_UNSUPPORTED;
    }

    return On ? SubsysOn (Cphy) : EFI_SUCCESS;
  }

  if ((Name == NULL) || (AsciiStrCmp (Name, "combo0-usb-phy") != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: PHY \"%a\" not supported\n", __func__, Cphy->Path, (Name != NULL) ? Name : "?"));
    return EFI_UNSUPPORTED;
  }

  if (On == Cphy->Combo0UsbOn) {
    return EFI_SUCCESS;
  }

  if (!On) {
    Combo0UsbOff (Cphy);
    Cphy->Combo0UsbOn = FALSE;
    return EFI_SUCCESS;
  }

  Status = SubsysOn (Cphy);
  if (!EFI_ERROR (Status)) {
    Status = Combo0UsbOn (Cphy);
  }

  Cphy->Combo0UsbOn = !EFI_ERROR (Status);
  return Status;
}

STATIC
VOID
EFIAPI
ComboPhyReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUN60I_COMBOPHY  *Cphy;
  UINT64           Base;
  UINT32           Phandle;
  INT32            Combo0;
  INT32            Combo1;
  EFI_HANDLE       Handle;
  EFI_STATUS       Status;

  Phandle = FdtDeviceGetPhandle (Fdt, Node);
  Combo0  = FdtFirstSubnode (Fdt, Node);
  while ((Combo0 >= 0) && (AsciiStrnCmp (FdtGetName ((VOID *)Fdt, Combo0, NULL), "combo-phy0", 10) != 0)) {
    Combo0 = FdtNextSubnode (Fdt, Combo0);
  }

  if ((Phandle == 0) || (Combo0 < 0)) {
    DEBUG ((DEBUG_ERROR, "%a: no phandle or combo-phy0\n", __func__));
    return;
  }

  Cphy = AllocateZeroPool (sizeof (*Cphy));
  if (Cphy == NULL) {
    return;
  }

  Cphy->Fdt = Fdt;
  FdtGetPath ((VOID *)Fdt, Node, Cphy->Path, sizeof (Cphy->Path));
  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    goto Fail;
  }

  Cphy->Subsys = (UINTN)Base;
  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 1, &Base, NULL))) {
    goto Fail;
  }

  Cphy->Combo = (UINTN)Base;
  if (EFI_ERROR (FdtHelperGetReg (Fdt, Combo0, 0, &Base, NULL))) {
    goto Fail;
  }

  Cphy->Combo0Top = (UINTN)Base;
  if (EFI_ERROR (FdtHelperGetReg (Fdt, Combo0, 1, &Base, NULL))) {
    goto Fail;
  }

  Cphy->Combo0Phy    = (UINTN)Base;
  Cphy->UdpSupported = FdtGetProp (Fdt, Node, "udp-disable", NULL) == NULL;

  for (Combo1 = FdtFirstSubnode (Fdt, Node); Combo1 >= 0; Combo1 = FdtNextSubnode (Fdt, Combo1)) {
    if ((AsciiStrnCmp (FdtGetName ((VOID *)Fdt, Combo1, NULL), "combo-phy1", 10) == 0) &&
        !EFI_ERROR (FdtHelperGetReg (Fdt, Combo1, 0, &Base, NULL)))
    {
      Cphy->Combo1Top = (UINTN)Base;
      if (!EFI_ERROR (FdtHelperGetReg (Fdt, Combo1, 1, &Base, NULL))) {
        Cphy->Combo1Phy = (UINTN)Base;
      }

      break;
    }
  }

  Cphy->Phy.Header.Revision = FDT_PROVIDER_REVISION;
  Cphy->Phy.Header.Phandle  = Phandle;
  Cphy->Phy.Power           = ComboPhyPower;
  Cphy->Phy.SetMode         = ComboPhySetMode;
  Handle                    = NULL;
  //
  // Sub-system up at once (the vendor driver does it at probe): the USB 2.0
  // PHY registers of the DRD sit behind its USB 3.1 bus clocks, and are set
  // up before the USB 3 PHY starts.
  //
  SubsysOn (Cphy);

  Status                    = gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtPhyProtocolGuid, &Cphy->Phy, NULL);
  DEBUG ((DEBUG_INFO, "%a: %a (combo0 0x%lx / 0x%lx): %r\n", __func__, Cphy->Path, (UINT64)Cphy->Combo0Top,
    (UINT64)Cphy->Combo0Phy, Status));
  return;

Fail:
  DEBUG ((DEBUG_ERROR, "%a: %a: bad \"reg\"\n", __func__, Cphy->Path));
  FreePool (Cphy);
}

EFI_STATUS
EFIAPI
Sun60iComboPhyDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Node;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Node = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,cadence-combophy");
       Node >= 0;
       Node = FdtNodeOffsetByCompatible (Fdt, Node, "allwinner,cadence-combophy"))
  {
    if (FdtHelperIsAvailable (Fdt, Node)) {
      FdtDeviceWhenReady (Fdt, Node, ComboPhyReady, NULL);
    }
  }

  return EFI_SUCCESS;
}
