# 存储、PCIe 与 USB 状态矩阵

> [English](../../en/status/storage-usb-pcie.md) | 中文

返回 [README.zh.md](../../../README.zh.md)。

## 功能与驱动状态表

| 组件 | 源码路径 | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | A7A (`sun60iw2`) | 说明 |
|---|---|---|---|---|---|
| **DesignWare UFS 主控制器与 PHY** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iUfsGlueDxe/`、`Silicon/Synopsys/DesignWare/Library/DwUfsPhyLib/` | ✅ 已验证 | 🟡 不适用（无 UFS） | 🚧 适配中 | 在 A7Z 上从 UFS 引导 Windows 11 ARM64 并支持 A7A 的 UFS/eMMC 复合座；无 UFS 介质时由 `Sun60iUfsGlueDxe` 与 `AcpiDtDxe` 动态禁用 |
| **全志 SMHC（SD / eMMC）与 PassThru** | `Silicon/Allwinner/Drivers/SunxiSmhcDxe/`、`Silicon/Common/Drivers/SdMmcPassThruDxe/` | 🚧 已验证（SD：SDR104） | 🚧 已验证（HS） | 🚧 适配中 | 支持从 eMMC 与 microSD 启动 Windows；A7Z 的 SD 卡以 SDR104（200 MHz）运行；CM-A7 的 UHS-I 与 eMMC HS200 尚未验证 |
| **PCIe 根复合体与 ECAM** | `Silicon/Allwinner/Drivers/SunxiPcieDxe/`、`SunxiPciHostBridgeLib/`、`SunxiPciSegmentLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 完成链路训练并将 ECAM 移交给 Windows 收件箱 `pci.sys` 及 NVMe 引导/存储 |
| **DWC3 USB 3.0 主控制器与 Glue** | `Silicon/Synopsys/DesignWare/Drivers/DwUsb3Dxe/`、`Sun60iUsb3GlueDxe/` | ✅ 已验证（USB2/3） | ✅ 已验证 | 🚧 适配中 | UEFI 下 XHCI 键鼠与 USB 引导正常；USB-C SuperSpeed 与 DP Alt Combo PHY 持续收敛中 |
| **Combo PHY（USB3 / DP Alt）** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iComboPhyDxe/` | 🚧 进行中 | 🚧 进行中 | 🚧 进行中 | 初始化 A733 Combo PHY；DP Alt 与 USB3 双角色切换持续调优中 |
| **USB 2.0 PHY 与 OTG / MUSB** | `Silicon/Allwinner/Drivers/SunxiUsb2PhyDxe/`、`SunxiUsbOtgDxe/`、`Silicon/Mentor/InventraUsb/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 支持 USB 主机与从机角色（Fastboot 与 USB 大容量存储模拟） |
| **Type-C TCPCI 控制器** | `Silicon/Common/Drivers/TcpciDxe/` | ✅ 已验证 | 🟡 视载板而定 | 🟡 不适用（无 TCPCI） | UEFI 阶段检测 Type-C 端口状态、供电与角色（A7Z 板载 ET7304） |
| **Fastboot 与 USB 大容量存储设备** | `Platform/Common/Drivers/FastbootPlatformDxe/`、`Silicon/Common/Drivers/UsbStorageDeviceDxe/`、`UsbStorageDeviceApp/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 通过 OTG 提供 Fastboot 刷写与 UEFI USB 大容量存储挂载功能 |
