## @file
#  FvMain silicon modules for sun60i: vendor-neutral DT infrastructure,
#  Allwinner common code, then sun60i specific drivers.
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

!include Silicon/Common/Common.fdf.inc
!include Silicon/Allwinner/Allwinner.fdf.inc

  #
  # UFS
  #
  INF Silicon/Allwinner/Sun60i/Drivers/Sun60iUfsGlueDxe/Sun60iUfsGlueDxe.inf
  INF MdeModulePkg/Bus/Pci/UfsPciHcDxe/UfsPciHcDxe.inf
  INF MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf

  #
  # Power domains
  #
  INF Silicon/Allwinner/Sun60i/Drivers/Sun60iPckDxe/Sun60iPckDxe.inf
  INF Silicon/Allwinner/Sun60i/Drivers/Sun60iCpuPllDxe/Sun60iCpuPllDxe.inf

  #
  # USB 3.1 DRD
  #
  INF Silicon/Allwinner/Drivers/SunxiUsb2PhyDxe/SunxiUsb2PhyDxe.inf
  INF Silicon/Allwinner/Sun60i/Drivers/Sun60iComboPhyDxe/Sun60iComboPhyDxe.inf
  INF Silicon/Allwinner/Sun60i/Drivers/Sun60iUsb3GlueDxe/Sun60iUsb3GlueDxe.inf
  INF Silicon/Synopsys/DesignWare/Drivers/DwUsb3Dxe/DwUsb3Dxe.inf
  INF Silicon/Allwinner/Drivers/SunxiUsbOtgDxe/SunxiUsbOtgDxe.inf
  INF Silicon/Mentor/InventraUsb/Drivers/InventraUsbDxe/InventraUsbDxe.inf
  INF Silicon/Allwinner/Sun60i/Drivers/Sun60iDisplayDxe/Sun60iDisplayDxe.inf

  #
  # PCIe
  #
  INF Silicon/Allwinner/Drivers/SunxiPcieDxe/SunxiPcieDxe.inf
  INF ArmPkg/Drivers/ArmPciCpuIo2Dxe/ArmPciCpuIo2Dxe.inf
  INF EmbeddedPkg/Drivers/NonCoherentIoMmuDxe/NonCoherentIoMmuDxe.inf
  INF MdeModulePkg/Bus/Pci/PciHostBridgeDxe/PciHostBridgeDxe.inf
  INF MdeModulePkg/Bus/Pci/PciBusDxe/PciBusDxe.inf
  INF MdeModulePkg/Bus/Pci/NvmExpressDxe/NvmExpressDxe.inf
  INF MdeModulePkg/Bus/Pci/SataControllerDxe/SataControllerDxe.inf
  INF MdeModulePkg/Bus/Ata/AtaAtapiPassThru/AtaAtapiPassThru.inf
  INF MdeModulePkg/Bus/Ata/AtaBusDxe/AtaBusDxe.inf

  #
  # Network
  #
  INF Silicon/Allwinner/Drivers/SunxiGmacDxe/SunxiGmacDxe.inf
  INF SecurityPkg/Hash2DxeCrypto/Hash2DxeCrypto.inf
  INF ShellPkg/DynamicCommand/TftpDynamicCommand/TftpDynamicCommand.inf
  INF ShellPkg/DynamicCommand/HttpDynamicCommand/HttpDynamicCommand.inf
!include NetworkPkg/Network.fdf.inc
