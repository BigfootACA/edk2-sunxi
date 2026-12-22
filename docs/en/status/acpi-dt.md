# ACPI & Device Tree Generator (`AcpiDtDxe`) Status Matrix

> English | [中文](../../zh/status/acpi-dt.md)

Back to [README](../../../README.md).

## Overview

`Silicon/Common/Drivers/AcpiDtDxe/` dynamically generates Windows-compatible ACPI tables directly from the active board + SoC Device Tree at boot time, eliminating hand-maintained per-board ASL files. All Allwinner IP blocks are exposed with `ACPI\RADXA000`–`ACPI\RADXAFFF` hardware IDs and Linux-style `_DSD` `compatible` properties consumed by [windows-sunxi](https://github.com/BigfootACA/windows-sunxi).

## Core ACPI Tables

| Table | Generator Source | Status | Notes |
|---|---|---|---|
| **FADT / MADT / GTDT** | `AcpiDtDxe.c`, `Drivers/Cpu.c`, `Drivers/Timer.c`, `Drivers/Psci.c` | ✅ Verified | GICv3, PSCI compliant boot, EL2/virtual timer IRQ wiring |
| **PPTT / LPI** | `Drivers/Cpu.c`, `Drivers/Lpi.c` | ✅ Verified | Asymmetric 2× A76 + 6× A55 topology & low-power idle states |
| **MCFG** | `Drivers/SunxiPcie.c` | ✅ Verified | Exposes ECAM PCIe config space for inbox Windows `pci.sys` + NVMe |
| **SPCR / DBG2** | `Drivers/Uart.c`, `Drivers/SunxiKdMusb.c` | ✅ Verified | UART0 serial console & KDNET MUSB (`0x8003`/`0x1F3A`) / RTL8125 debug ports |
| **CSRT** | `Drivers/SunxiDma.c` | ✅ Verified | Exposes Sunxi DMA controller descriptors for `HalExtSunxiDma.dll` |
| **TPM2** | `Drivers/OpteeFtpm.c` | ✅ Verified | Generated when OP-TEE fTPM CRB payload is active (A7Z FEL verified) |
| **DSDT** | `Drivers/*.c` (see device table below) | ✅ Verified | Dynamically assembled AML with `_CRS`, `_DSD`, `_DEP`, `_PRW`, thermal zones |

## Generated DSDT Device Nodes

| Subsystem | Generator File | ACPI `_HID` / Object | Status | Notes |
|---|---|---|---|---|
| **PEP / Clocks / Resets / DVFS** | `SunxiPep.c`, `SunxiDvfs.c`, `SunxiGpuDvfs.c`, `SunxiNsi.c` | `ACPI\RADXA001` | ✅ Verified | Supplies clock/reset/power/OPP tables + NSI bandwidth tables to `sunxi_pep` |
| **Watchdog & IOMMU** | `SunxiWdt.c`, `SunxiIommu.c` | `ACPI\RADXA020`, `RADXA030` | ✅ Verified | Primary IOMMU verified; Instance 0 partial (`VE_ENC` verified) |
| **OP-TEE RawFS / fTPM** | `OpteeRawFs.c`, `OpteeFtpm.c` | `ACPI\RADXA040`, `MSFT0101` | ✅ Verified | Verified on A7Z (UFS LU0 rawfs); CM-A7 wired to onboard eMMC (`sdc2`) rawfs (`15.5–16 MiB`) |
| **GPIO / I2C / UART / PWM / GPADC / LRADC** | `SunxiGpio.c`, `SunxiTwi.c`, `SunxiUart.c`, `SunxiPwm.c`, `SunxiGpadc.c`, `SunxiLradc.c` | `RADXA100`–`170`, `600` | ✅ Verified | Full `_CRS` + `_DSD` pin/bus/channel descriptors |
| **UFS & SD/MMC** | `Ufs.c`, `SunxiMmc.c` | `RADXA200`, `RADXA210` | ✅ Verified | Drives `sunxi_dw_ufs` and `sunxi_mmc` boot storage |
| **USB (DWC3 / URS / Type-C / EHCI / OHCI / MUSB)** | `Usb.c`, `SunxiUsbHost.c`, `SunxiKdMusb.c` | `RADXA301`–`342` | ✅ Verified | Covers URS dual-role, TCPCI Type-C, EHCI/OHCI, MUSB |
| **GMAC & Wireless Power** | `Sunxi.c`, `SunxiWlan.c` | `RADXA400`, `RADXA410` | ✅ Verified | Wireless power/reset verified (A7Z AIC8800); GMAC node ready |
| **AXP PMIC / Thermal Zones / Fan** | `SunxiThs.c`, `SunxiPwm.c`, `Drivers/Cooling.h` | `RADXA500`–`512`, `TZCL`/`TZCB` | ✅ Verified | 6 thermal zones with `_PSV` (95 °C) and `_CRT` (110 °C) verified on A7Z & CM-A7 |
| **RTC / IR / LEDs** | `SunxiRtc.c`, `SunxiIr.c`, `SunxiIrTx.c`, `SunxiLed.c` | `ACPI000E`, `RADXA610`–`621` | ✅ Verified | `\_SB.RTC0` Windows writeback verified; IR_TX node present (board DTS disabled) |
| **Audio** | `SunxiAudio.c` | `RADXA700`–`730` | 🟡 Build-only | HDMI / I2S / DMIC / SPDIF ACPI descriptors generated |
| **Display & PowerVR GPU** | `SunxiDisplay.c`, `SunxiGpuDvfs.c` | `RADXA800`–`802` | ✅ Verified | DE352 + HDMI + PowerVR BXM-4-64 + OPP/thermal integration |
| **Cedar VE / VE2 / G2D / NPU / DI / CE** | `SunxiVe.c`, `SunxiVe2.c`, `SunxiG2d.c`, `SunxiNpu.c`, `SunxiDeinterlacer.c`, `SunxiCe.c` | `RADXA900`–`940`, `RADXAA00` | ✅ Verified | All multimedia/AI/crypto nodes verified with `windows-sunxi` drivers |
