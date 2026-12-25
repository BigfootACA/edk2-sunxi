# Storage, PCIe & USB Status Matrix

> English | [中文](../../zh/status/storage-usb-pcie.md)

Back to [README](../../../README.md).

## Feature & Driver Matrix

| Component | Source Path | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | Notes |
|---|---|---|---|---|
| **DesignWare UFS Host & PHY** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iUfsGlueDxe/`, `Silicon/Synopsys/DesignWare/Library/DwUfsPhyLib/` | ✅ Verified | 🟡 N/A (no UFS) | Boots Windows 11 ARM64 from UFS on Cubie A7Z; includes `DwUfsHciTest` UEFI app |
| **Sunxi SMHC (SD / eMMC) + PassThru** | `Silicon/Allwinner/Drivers/SunxiSmhcDxe/`, `Silicon/Common/Drivers/SdMmcPassThruDxe/` | 🚧 Verified (SD: SDR104) | 🚧 Verified (HS) | Boots Windows from eMMC & microSD; SD cards run in SDR104 (200 MHz) on the A7Z; UHS-I on the CM-A7 and eMMC HS200 are not verified yet |
| **PCIe Root Complex & ECAM** | `Silicon/Allwinner/Drivers/SunxiPcieDxe/`, `SunxiPciHostBridgeLib/`, `SunxiPciSegmentLib/` | ✅ Verified | ✅ Verified | Link training + ECAM handoff to Windows inbox `pci.sys` & NVMe boot/storage |
| **DWC3 USB 3.0 Host & Glue** | `Silicon/Synopsys/DesignWare/Drivers/DwUsb3Dxe/`, `Sun60iUsb3GlueDxe/` | ✅ Verified (USB2/3) | ✅ Verified | UEFI XHCI keyboard/USB boot; USB-C SuperSpeed + DP Alt Mode Combo PHY tuning ongoing |
| **Combo PHY (USB3 / DP Alt)** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iComboPhyDxe/` | 🚧 In progress | 🚧 In progress | Initializes A733 Combo PHY; DP Alt + USB3 dual-role convergence ongoing |
| **USB 2.0 PHY & OTG / MUSB** | `Silicon/Allwinner/Drivers/SunxiUsb2PhyDxe/`, `SunxiUsbOtgDxe/`, `Silicon/Mentor/InventraUsb/` | ✅ Verified | ✅ Verified | Supports USB host and device roles (Fastboot & USB Mass Storage gadget) |
| **Type-C TCPCI Controller** | `Silicon/Common/Drivers/TcpciDxe/` | ✅ Verified | 🟡 Board-dep | Type-C port state & power/role detection in UEFI |
| **Fastboot & USB Mass Storage Gadget** | `Platform/Common/Drivers/FastbootPlatformDxe/`, `Silicon/Common/Drivers/UsbStorageDeviceDxe/`, `UsbStorageDeviceApp/` | ✅ Verified | ✅ Verified | Exposes Fastboot & UEFI USB Mass Storage over OTG for flashing/debugging |
