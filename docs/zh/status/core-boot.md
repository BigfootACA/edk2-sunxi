# 核心启动、CPU、内存与平台状态矩阵

> [English](../../en/status/core-boot.md) | 中文

返回 [README.zh.md](../../../README.zh.md)。

## 概述

覆盖厂商 `BOOT0` / `BL31` / `SCP` 向 AArch64 UEFI（`*_EFI.fd`）的早期交接、EL2 虚拟化入口、内存探测与 `BOOT0` DRAM 训练参数回写、时钟/复位/引脚复用、电源域控制器、看门狗、硬件随机数以及 SMBIOS 动态生成。

## 功能与驱动状态表

| 组件 | 源码路径 | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | A7A (`sun60iw2`) | 说明 |
|---|---|---|---|---|---|
| **BL31 → UEFI BL33 交接（`0x4A000000`）** | `Silicon/Allwinner/Library/SunxiPlatformPeiLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | `2,359,296 B` FD 镜像（`DEBUG` 约剩 220 KiB FV，`RELEASE` 约剩 530 KiB FV） |
| **EL2 启动（Hyper-V / VBS 前置条件）** | `Platform/Radxa/{CubieA7Z,CMA7,CubieA7A}/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | Windows 以 EL2 启动，已在 A7Z 验证 Hyper-V 与 VBS 正常运行 |
| **DRAM 探测与 `BOOT0` 参数回写** | `Silicon/Allwinner/Drivers/SunxiDramParaDxe/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 按 `BOOT0` 动态探测 LPDDR5 容量（4/8/12+ GiB）并在 `ReadyToBoot` 回写训练参数；FEL 启动及参数表不匹配时自动跳过 |
| **ARM GICv3 与通用定时器（FDT 驱动）** | `Silicon/Common/Library/FdtArmGicLib/`、`FdtArmTimerLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 从 DTB 动态解析 GIC 分发器/重分发器、MBI 区间（`248..287`）及架构定时器中断 |
| **时钟控制单元（CCU）与 CPU PLL** | `Silicon/Allwinner/Drivers/SunxiCcuDxe/`、`Sun60iCpuPllDxe/`、`A733CcuDataLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 配置 A733 大小核簇（2× A76 + 6× A55）及外设时钟 |
| **引脚复用（Pinctrl / GPIO Mux）** | `Silicon/Allwinner/Drivers/SunxiPinctrlDxe/`、`A733PinctrlDataLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 按 FDT 状态配置 UART、SD/eMMC、I2C、PCIe、GMAC、HDMI/DSI、CSI 与 USB 引脚复用 |
| **电源域控制器（PCK / PPU）** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iPckDxe/`、`ArmPpuLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 上电启动 UEFI 引导阶段所需的 SoC 电源域 |
| **看门狗与系统复位** | `Silicon/Allwinner/Drivers/SunxiWatchdogDxe/`、`SunxiWdtResetSystemLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 支持 PSCI 冷/热复位及全志看门狗回退复位 |
| **硬件随机数（Crypto Engine TRNG）** | `Silicon/Allwinner/Drivers/SunxiCeRngDxe/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 提供由全志 CE 硬件 TRNG 支撑的 `EFI_RNG_PROTOCOL` |
| **基于设备树的 SMBIOS 生成** | `Silicon/Common/Drivers/SmbiosDtDxe/`、`SunxiSmbiosPlatformLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 为 Windows 动态填充 Type 0/1/2/3/4/16/17/19 SMBIOS 表 |
| **PSCI 探测工具** | `Platform/Common/Application/PsciProbeApp/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | UEFI Shell 诊断应用，用于查看 PSCI 特性与 CPU 电源状态 |
