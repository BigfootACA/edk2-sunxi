/** @file
  Started Allwinner PCIe root complexes, handed from SunxiPcieDxe to the
  PCI host bridge (SunxiPciHostBridgeLib, SunxiPciSegmentLib). Installed
  once, after every enabled controller in the device tree has been set up;
  PciHostBridgeDxe is dispatched on it (library depex).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_PCIE_HOST_PROTOCOL_H_
#define SUNXI_PCIE_HOST_PROTOCOL_H_

#define SUNXI_PCIE_HOST_PROTOCOL_GUID \
  { 0x3b1e2f7c, 0x9a4d, 0x4c61, { 0x8e, 0x52, 0x1d, 0x6a, 0xf0, 0x37, 0xc9, 0x84 } }

//
// A CPU window and the PCI address it reaches (Size 0: none).
//
typedef struct {
  UINT64    Cpu;
  UINT64    Pci;
  UINT64    Size;
} SUNXI_PCIE_WINDOW;

typedef struct {
  UINT32               Segment;
  UINT8                BusMin;      // root port's bus
  UINT8                BusMax;
  BOOLEAN              LinkUp;
  BOOLEAN              Ecam;        // config window is a static ECAM (bus BusMin + 1 at Cfg.Cpu + 1 MiB, ...)
  UINT64               Dbi;         // DesignWare DBI (root port config space at +0)
  SUNXI_PCIE_WINDOW    Cfg;         // config window (iATU region 0)
  SUNXI_PCIE_WINDOW    Io;
  SUNXI_PCIE_WINDOW    Mem;         // 32-bit non-prefetchable
  SUNXI_PCIE_WINDOW    PMem;        // prefetchable (may be empty)
  SUNXI_PCIE_WINDOW    Mem64;       // above 4 GiB (may be empty)
} SUNXI_PCIE_HOST;

typedef struct {
  UINTN              Count;
  SUNXI_PCIE_HOST    *Hosts;
} SUNXI_PCIE_HOST_PROTOCOL;

extern EFI_GUID  gSunxiPcieHostProtocolGuid;

#endif
