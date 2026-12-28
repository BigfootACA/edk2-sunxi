# 显示、总线、电源与网络状态矩阵

> [English](../../en/status/display-peripherals.md) | 中文

返回 [README.zh.md](../../../README.zh.md)。

## 功能与驱动状态表

| 组件 | 源码路径 | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | A7A (`sun60iw2`) | 说明 |
|---|---|---|---|---|---|
| **DE352 显示引擎、DW HDMI 与 MIPI-DSI GOP** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iDisplayDxe/`、`Silicon/Synopsys/DesignWare/Library/DwHdmiLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | UEFI 阶段点亮 HDMI 或由叠加层启用的 MIPI-DSI GOP 帧缓冲，并平滑移交给 Windows 下的 `sunxi_gpu` |
| **AXP8191 PMIC 调压器** | `Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 通过 S_TWI0 / I2C 控制存储、显示、USB 与外设各路供电轨 |
| **固定稳压器（Fixed Regulator）** | `Silicon/Common/Drivers/FixedRegulatorDxe/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 由设备树驱动的 GPIO 固定电压开关 |
| **TWI / I2C 主控制器** | `Silicon/Allwinner/Drivers/SunxiTwiDxe/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 支撑 AXP PMIC、TCPCI Type-C、HDMI EDID/DDC、GT911 触摸与 CSI 传感器探测 |
| **PWM 控制器** | `Silicon/Allwinner/Drivers/SunxiPwmDxe/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 驱动板载 PWM 通道（散热风扇 / 背光） |
| **实时时钟（RTC）** | `Silicon/Allwinner/Library/SunxiRtcLib/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | UEFI `GetTime`/`SetTime` 与 Windows `ACPI000E` 回写均已跨热重启验证（A7Z 硬件无纽扣电池） |
| **SCP / ARISC 核间邮箱** | `Silicon/Allwinner/Drivers/SunxiScpDxe/`、`Silicon/Allwinner/Application/SunxiScpTest/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 与全志 SCP 固件通信；附带 `SunxiScpTest` UEFI 诊断应用 |
| **DesignWare GMAC 以太网** | `Silicon/Allwinner/Drivers/SunxiGmacDxe/`、`AcpiDtDxe/Drivers/SunxiGmac.c` | 🟡 不适用（无 GMAC） | 🟡 视载板而定 | 🚧 适配中 | UEFI SNP 网络驱动与面向 `sunxi_gmac` 的 `RADXA400` 交接（Cubie A7A 板载千兆网口） |
| **GPU / RTL DMA 探测应用** | `Silicon/Allwinner/Sun60i/A733/Application/A733GpuProbeApp/`、`Platform/Radxa/CMA7/RtlDmaTest/` | ✅ 已验证 | ✅ 已验证 | 🚧 适配中 | 用于 A733 PowerVR 与 CM-A7 RTL8125 DMA 适配排错的 UEFI Shell 应用 |
