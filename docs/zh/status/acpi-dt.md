# ACPI 与设备树生成器（`AcpiDtDxe`）状态矩阵

> [English](../../en/status/acpi-dt.md) | 中文

返回 [README.zh.md](../../../README.zh.md)。

## 概述

`Silicon/Common/Drivers/AcpiDtDxe/` 在启动时直接根据当前板卡与 SoC 的 Linux Device Tree 动态生成兼容 Windows 的 ACPI 表，无需手工维护按板定制的 ASL 源码。全部全志硬件 IP 块均统一分配 `ACPI\RADXA000`–`ACPI\RADXAFFF` 硬件 ID，并附带 Linux 风格的 `_DSD` `compatible` 属性供 [windows-sunxi](https://github.com/BigfootACA/windows-sunxi) 驱动消费。

## 核心 ACPI 表

| ACPI 表 | 生成器源码 | 状态 | 说明 |
|---|---|---|---|
| **FADT / MADT / GTDT** | `AcpiDtDxe.c`、`Drivers/Cpu.c`、`Drivers/Timer.c`、`Drivers/Psci.c` | ✅ 已验证 | GICv3、PSCI 规范引导、EL2 与虚拟定时器中断接线 |
| **PPTT / LPI** | `Drivers/Cpu.c`、`Drivers/Lpi.c` | ✅ 已验证 | 非对称 2× A76 + 6× A55 拓扑与低功耗空闲状态 |
| **MCFG** | `Drivers/SunxiPcie.c` | ✅ 已验证 | 暴露 PCIe ECAM 配置空间供 Windows 收件箱 `pci.sys` 与 NVMe 使用 |
| **SPCR / DBG2** | `Drivers/Uart.c`、`Drivers/SunxiKdMusb.c` | ✅ 已验证 | UART0 串口控制台以及 KDNET MUSB（`0x8003`/`0x1F3A`）/ RTL8125 调试口 |
| **CSRT** | `Drivers/SunxiDma.c` | ✅ 已验证 | 暴露全志 DMA 控制器描述符供 `HalExtSunxiDma.dll` 使用 |
| **TPM2** | `Drivers/OpteeFtpm.c` | ✅ 已验证 | 启用 OP-TEE fTPM CRB 载荷时自动生成（已在 A7Z FEL 验证） |
| **DSDT** | `Drivers/*.c`（见下表） | ✅ 已验证 | 动态拼装含 `_CRS`、`_DSD`、`_DEP`、`_PRW` 及热区的 AML |

## 动态生成的 DSDT 设备节点

| 子系统 | 生成器文件 | ACPI `_HID` / 对象 | 状态 | 说明 |
|---|---|---|---|---|
| **PEP / 时钟 / 复位 / DVFS** | `SunxiPep.c`、`SunxiDvfs.c`、`SunxiGpuDvfs.c`、`SunxiNsi.c` | `ACPI\RADXA001` | ✅ 已验证 | 向 `sunxi_pep` 提供时钟、复位、电源域、OPP 调频表与 NSI 带宽表 |
| **看门狗与 IOMMU** | `SunxiWdt.c`、`SunxiIommu.c` | `ACPI\RADXA020`、`RADXA030` | ✅ 已验证 | 主 IOMMU 已验证；Instance 0 部分验证（`VE_ENC` 已通过） |
| **OP-TEE RawFS / fTPM** | `OpteeRawFs.c`、`OpteeFtpm.c` | `ACPI\RADXA040`、`MSFT0101` | ✅ 已验证 | 已在 A7Z（UFS LU0 rawfs）验证；Cubie A7A 使用 UFS LU0，CM-A7 使用板载 eMMC（`sdc2`）rawfs（`15.5–16 MiB`） |
| **GPIO / I2C / UART / PWM / GPADC / LRADC / 触摸** | `SunxiGpio.c`、`SunxiTwi.c`、`SunxiUart.c`、`SunxiPwm.c`、`SunxiGpadc.c`、`SunxiLradc.c` | `RADXA100`–`170`、`600`、`630` | ✅ 已验证 | 完整的 `_CRS` 与 `_DSD` 引脚/总线/通道描述符；发布 Goodix GT911/GT9271 触摸（`RADXA630`）前通过 I2C 实测探测 |
| **UFS 与 SD/MMC** | `Ufs.c`、`SunxiMmc.c` | `RADXA200`、`RADXA210` | ✅ 已验证 | 支撑 `sunxi_dw_ufs` 与 `sunxi_mmc` 系统启动盘；`Ufs.c` 按运行时 UFS 在位状态动态发布 `\_SB.UFS0` 且不篡改 DT |
| **USB（DWC3 / URS / Type-C / EHCI / OHCI / MUSB）** | `Usb.c`、`SunxiUsbHost.c`、`SunxiKdMusb.c` | `RADXA301`–`342` | ✅ 已验证 | 覆盖 URS 双角色、TCPCI Type-C、EHCI/OHCI 与 MUSB |
| **GMAC 与无线电源控制** | `SunxiGmac.c`、`SunxiWlan.c` | `RADXA400`、`RADXA410` | ✅ 已验证 | 无线模组供电/复位已验证（A7Z AIC8800）；`SunxiGmac.c` 校验 CCU 门控、EQoS 交接与 MAC 地址供 `sunxi_gmac` 使用 |
| **AXP PMIC / 热区 / 风扇** | `SunxiThs.c`、`SunxiPwm.c`、`Drivers/Cooling.h` | `RADXA500`–`512`、`TZCL`/`TZCB` | ✅ 已验证 | 覆盖 A7Z、CM-A7 与 Cubie A7A 的 6 个热区（含 `_PSV` 与 `_CRT` 110 °C） |
| **RTC / 红外 / LED** | `SunxiRtc.c`、`SunxiIr.c`、`SunxiIrTx.c`、`SunxiLed.c` | `ACPI000E`、`RADXA610`–`621` | ✅ 已验证 | `\_SB.RTC0` Windows 回写已验证；IR_TX 节点已就绪（板级 DTS 默认关闭） |
| **音频** | `SunxiAudio.c` | `RADXA700`–`730` | 🟡 仅构建 | 生成 HDMI / I2S / DMIC / SPDIF 的 ACPI 描述符 |
| **显示引擎与 PowerVR GPU** | `SunxiDisplay.c`、`SunxiGpuDvfs.c` | `RADXA800`–`802` | ✅ 已验证 | DE352 + HDMI / MIPI-DSI GOP 交接 + PowerVR BXM-4-64 含 OPP 调频与温控联动 |
| **Cedar VE / VE2 / VIN 相机 / G2D / NPU / DI / CE** | `SunxiVe.c`、`SunxiVe2.c`、`SunxiVin.c`、`SunxiG2d.c`、`SunxiNpu.c`、`SunxiDeinterlacer.c`、`SunxiCe.c` | `RADXA900`–`940`、`RADXAA00` | ✅ 已验证 | 多媒体、AI 与加解密节点，以及实测探测的 MIPI CSI-2 / VIN / ISP0 / VIPP0 相机（`RADXA930`） |
