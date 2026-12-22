/** @file
  Allwinner PCIe controller (DesignWare PCIe core + Allwinner "user defined"
  application registers), register layout shared by the host driver and
  the config space library. Offsets from the "dbi" window.

  Source: vendor BSP (radxa/allwinner-bsp drivers/pcie/pcie-sunxi.h,
  pcie-sunxi-rc.c, pcie-sunxi-plat.c).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_PCIE_REGS_H_
#define SUNXI_PCIE_REGS_H_

//
// DesignWare port logic (DBI)
//
#define SUNXI_PCIE_PORT_LINK_CONTROL       0x0710
#define   SUNXI_PCIE_LINK_MODE_MASK          (0x3FU << 16)
#define   SUNXI_PCIE_LINK_MODE_LANES(n)      ((((n) * 2) - 1) << 16)    // 1, 2, 4 lanes: 0x1, 0x3, 0x7
#define SUNXI_PCIE_LINK_WIDTH_SPEED_CTRL   0x080C
#define   SUNXI_PCIE_SPEED_CHANGE            BIT17
#define   SUNXI_PCIE_LINK_WIDTH_MASK         (0x1FFU << 8)
#define   SUNXI_PCIE_LINK_WIDTH(n)           ((n) << 8)
#define SUNXI_PCIE_MISC_CONTROL_1          0x08BC
#define   SUNXI_PCIE_DBI_RO_WR_EN            BIT0
#define SUNXI_PCIE_AMBA_ERROR_RESPONSE     0x08D0

//
// iATU, unrolled ("PCIE_ATU_*_OUTBOUND"): region n at 0x300000 + n * 0x200
//
#define SUNXI_PCIE_ATU_OB(n)               (0x300000 + (n) * 0x200)
#define SUNXI_PCIE_ATU_CR1                 0x00
#define   SUNXI_PCIE_ATU_TYPE_MEM            0x0
#define   SUNXI_PCIE_ATU_TYPE_IO             0x2
#define   SUNXI_PCIE_ATU_TYPE_CFG0           0x4
#define   SUNXI_PCIE_ATU_TYPE_CFG1           0x5
#define SUNXI_PCIE_ATU_CR2                 0x04
#define   SUNXI_PCIE_ATU_ENABLE              BIT31
#define   SUNXI_PCIE_ATU_CFG_SHIFT           BIT28      // target BDF = AXI address [27:12] (ECAM)
#define SUNXI_PCIE_ATU_LOWER_BASE          0x08
#define SUNXI_PCIE_ATU_UPPER_BASE          0x0C
#define SUNXI_PCIE_ATU_LIMIT               0x10
#define SUNXI_PCIE_ATU_LOWER_TARGET        0x14
#define SUNXI_PCIE_ATU_UPPER_TARGET        0x18
#define SUNXI_PCIE_ATU_BDF(Bus, Dev, Fn)   (((UINT32)(Bus) << 24) | ((UINT32)(Dev) << 19) | ((UINT32)(Fn) << 16))

//
// Outbound region use: 0 config (reprogrammed per target), then MEM, IO.
//
#define SUNXI_PCIE_ATU_REGION_CFG          0          // ECAM: type 0, root port's secondary bus, device 0
#define SUNXI_PCIE_ATU_REGION_CFG1         1          // ECAM: type 1, the buses beyond
#define SUNXI_PCIE_ATU_REGION_FIRST_MEM    2

//
// ECAM through the iATU "CFG shift" feature: the config window, 256 MiB
// aligned, is bus << 20 | device << 15 | function << 12 for every bus
// below the root port. The root port's own bus is not in it (DBI).
//
#define SUNXI_PCIE_ECAM_ALIGN              SIZE_256MB
#define SUNXI_PCIE_ECAM_BUS_SIZE           SIZE_1MB
#define SUNXI_PCIE_ECAM_DEVICE_SIZE        SIZE_32KB

//
// Allwinner application registers (dbi + 0x400000)
//
#define SUNXI_PCIE_APP                     0x400000
#define SUNXI_PCIE_APP_LTSSM_CTRL          (SUNXI_PCIE_APP + 0x0C00)
#define   SUNXI_PCIE_LTSSM_ENABLE            BIT0
#define   SUNXI_PCIE_DEVICE_TYPE_MASK        (0xFU << 4)
#define   SUNXI_PCIE_DEVICE_TYPE_RC          BIT6
#define SUNXI_PCIE_APP_LINK_STAT           (SUNXI_PCIE_APP + 0x0E0C)
#define   SUNXI_PCIE_RDLH_LINK_UP            BIT1
#define   SUNXI_PCIE_SMLH_LINK_UP            BIT0
#define   SUNXI_PCIE_LINK_UP                 (SUNXI_PCIE_RDLH_LINK_UP | SUNXI_PCIE_SMLH_LINK_UP)

#endif
