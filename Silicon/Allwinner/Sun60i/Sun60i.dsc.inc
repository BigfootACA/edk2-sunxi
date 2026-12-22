## @file
#  sun60i family (A733 = sun60iw2, ...): BOOT0/BL31 "brandy 2.0" contract and
#  family-wide register layout constants. No MMIO addresses: those come from
#  the device tree.
#
#  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
#  SPDX-License-Identifier: GPL-2.0-or-later
##

[Defines]
  # Allwinner UART variant: DesignWare 8250, 32-bit registers, 4-byte stride,
  # 24 MHz APB_UART clock (A733 UM p.113 / p.1508).
  DEFINE SUNXI_UART_CLOCK          = 24000000
  # NetworkPkg is included (on-SoC GMAC): Shell gets ifconfig / ping.
  DEFINE SUNXI_NETWORK_ENABLE      = TRUE
!ifndef SUNXI_FALLBACK_UART_BASE
  DEFINE SUNXI_FALLBACK_UART_BASE  = 0x02500000
!endif

!include Platform/Common/PlatformCommon.dsc.inc
!include Silicon/Allwinner/Allwinner.dsc.inc

[PcdsFixedAtBuild.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdSerialRegisterStride|4
  gEfiMdeModulePkgTokenSpaceGuid.PcdSerialRegisterAccessWidth|32

  # DRAM starts at 0x40000000 on sun60i (the device tree /memory base must
  # match). SEC places the UEFI region below base + size, so the size is
  # the smallest DRAM any sun60i board ships with; the rest is added at
  # runtime from the size BOOT0 reports.
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x20000000

[Defines]
  DEFINE SUNXI_SILICON_FV_MODULES  = Silicon/Allwinner/Sun60i/Sun60i.Modules.fdf.inc

[LibraryClasses.common]
  DwUfsPhyLib|Silicon/Synopsys/DesignWare/Library/DwUfsPhyLib/DwUfsPhyLib.inf
  DwHdmiLib|Silicon/Synopsys/DesignWare/Library/DwHdmiLib/DwHdmiLib.inf

[Components.common]
  #
  # UFS: DesignWare UFS host (UFSHCI) + Allwinner glue, edk2 UFS stack
  #
  Silicon/Allwinner/Sun60i/Drivers/Sun60iUfsGlueDxe/Sun60iUfsGlueDxe.inf
  Silicon/Synopsys/DesignWare/Application/DwUfsHciTest/DwUfsHciTest.inf
  MdeModulePkg/Bus/Pci/UfsPciHcDxe/UfsPciHcDxe.inf {
    <LibraryClasses>
      # load before the variable services: OpteeStmmDxe needs the raw-area disk
      UefiDriverEntryPoint|Silicon/Common/Library/EarlyUefiDriverEntryPoint/EarlyUefiDriverEntryPoint.inf
  }
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf {
    <LibraryClasses>
      # load before the variable services: OpteeStmmDxe needs the raw-area disk
      UefiDriverEntryPoint|Silicon/Common/Library/EarlyUefiDriverEntryPoint/EarlyUefiDriverEntryPoint.inf
  }

[LibraryClasses.common]
  ArmPpuLib|Silicon/Common/Library/ArmPpuLib/ArmPpuLib.inf

[Components.common]
  # PCK-600 power domains (CoreLink PPU + sun60i variant)
  Silicon/Allwinner/Sun60i/Drivers/Sun60iPckDxe/Sun60iPckDxe.inf

  # CPU / DSU PLLs: performance domains and their handoff to ACPI
  Silicon/Allwinner/Sun60i/Drivers/Sun60iCpuPllDxe/Sun60iCpuPllDxe.inf

[Components.common]
  #
  # USB 3.1 DRD: DesignWare DWC3 core + sun60i glue, USB 2.0 PHY (Allwinner)
  # and SerDes combo PHY (Cadence), host through XhciDxe
  #
  Silicon/Allwinner/Drivers/SunxiUsb2PhyDxe/SunxiUsb2PhyDxe.inf
  Silicon/Allwinner/Sun60i/Drivers/Sun60iComboPhyDxe/Sun60iComboPhyDxe.inf
  Silicon/Allwinner/Sun60i/Drivers/Sun60iUsb3GlueDxe/Sun60iUsb3GlueDxe.inf
  Silicon/Synopsys/DesignWare/Drivers/DwUsb3Dxe/DwUsb3Dxe.inf
  Silicon/Allwinner/Drivers/SunxiUsbOtgDxe/SunxiUsbOtgDxe.inf
  Silicon/Mentor/InventraUsb/Drivers/InventraUsbDxe/InventraUsbDxe.inf
  Silicon/Allwinner/Sun60i/Drivers/Sun60iDisplayDxe/Sun60iDisplayDxe.inf

[PcdsDynamicDefault.common]
  # CPU address of PCI I/O port 0; SunxiPcieDxe sets it from the device tree.
  gEfiMdePkgTokenSpaceGuid.PcdPciIoTranslation|0x0

[Components.common]
  #
  # PCIe: Allwinner (DesignWare) root complex, edk2 PCI host bridge / bus,
  # PCIe storage. Non-coherent DMA through NonCoherentIoMmuDxe.
  #
  Silicon/Allwinner/Drivers/SunxiPcieDxe/SunxiPcieDxe.inf
  ArmPkg/Drivers/ArmPciCpuIo2Dxe/ArmPciCpuIo2Dxe.inf
  EmbeddedPkg/Drivers/NonCoherentIoMmuDxe/NonCoherentIoMmuDxe.inf
  MdeModulePkg/Bus/Pci/PciHostBridgeDxe/PciHostBridgeDxe.inf {
    <LibraryClasses>
      PciHostBridgeLib|Silicon/Allwinner/Library/SunxiPciHostBridgeLib/SunxiPciHostBridgeLib.inf
      PciSegmentLib|Silicon/Allwinner/Library/SunxiPciSegmentLib/SunxiPciSegmentLib.inf
  }
  MdeModulePkg/Bus/Pci/PciBusDxe/PciBusDxe.inf
  MdeModulePkg/Bus/Pci/NvmExpressDxe/NvmExpressDxe.inf
  MdeModulePkg/Bus/Pci/SataControllerDxe/SataControllerDxe.inf
  MdeModulePkg/Bus/Ata/AtaAtapiPassThru/AtaAtapiPassThru.inf
  MdeModulePkg/Bus/Ata/AtaBusDxe/AtaBusDxe.inf

#
# Network: on-SoC GMAC (DWC Ethernet QoS) + the full NetworkPkg stack:
# MNP / ARP / VLAN, IPv4 + IPv6 (DHCP4/6, UDP4/6, MTFTP4/6), TCP4/6, DNS,
# HTTP / HTTPS (TLS), HTTP and PXE boot, iSCSI, UNDI SNP for PCIe NICs.
# Shell: ifconfig / ifconfig6 / ping / ping6 (PlatformCommon) + tftp / http.
#
[Defines]
  DEFINE NETWORK_SNP_ENABLE             = TRUE
  DEFINE NETWORK_IP4_ENABLE             = TRUE
  DEFINE NETWORK_IP6_ENABLE             = TRUE
  DEFINE NETWORK_TLS_ENABLE             = TRUE
  DEFINE NETWORK_HTTP_ENABLE            = TRUE
  DEFINE NETWORK_HTTP_BOOT_ENABLE       = TRUE
  DEFINE NETWORK_ALLOW_HTTP_CONNECTIONS = TRUE
  DEFINE NETWORK_ISCSI_ENABLE           = TRUE
  DEFINE NETWORK_VLAN_ENABLE            = TRUE
  DEFINE NETWORK_PXE_BOOT_ENABLE        = TRUE

!include NetworkPkg/Network.dsc.inc

[LibraryClasses.common]
  # TLS (TlsDxe), HTTPS, iSCSI CHAP and the TCP ISN hash (Hash2DxeCrypto)
  BaseCryptLib|CryptoPkg/Library/BaseCryptLib/BaseCryptLib.inf
  OpensslLib|CryptoPkg/Library/OpensslLib/OpensslLib.inf
  IntrinsicLib|CryptoPkg/Library/IntrinsicLib/IntrinsicLib.inf
  TlsLib|CryptoPkg/Library/TlsLib/TlsLib.inf

[Components.common]
  Silicon/Allwinner/Drivers/SunxiGmacDxe/SunxiGmacDxe.inf
  # TcpDxe depends on EFI_HASH2_SERVICE_BINDING (ISN hashing).
  SecurityPkg/Hash2DxeCrypto/Hash2DxeCrypto.inf
  ShellPkg/DynamicCommand/TftpDynamicCommand/TftpDynamicCommand.inf {
    <PcdsFixedAtBuild>
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
  }
  ShellPkg/DynamicCommand/HttpDynamicCommand/HttpDynamicCommand.inf {
    <PcdsFixedAtBuild>
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
  }
