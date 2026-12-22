# Core Boot, CPU, Memory & Platform Status Matrix

> English | [中文](../../zh/status/core-boot.md)

Back to [README](../../../README.md).

## Overview

Covers early firmware handoff from vendor `BOOT0` / `BL31` / `SCP` into AArch64 UEFI (`*_EFI.fd`), EL2 hypervisor entry, memory sizing and `BOOT0` DRAM parameter writeback, clocks/resets/pinctrl, power controllers, watchdogs, entropy, and SMBIOS generation.

## Feature & Driver Matrix

| Component | Source Path | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | Notes |
|---|---|---|---|---|
| **BL31 → UEFI BL33 Handoff (`0x4A000000`)** | `Silicon/Allwinner/Library/SunxiPlatformPeiLib/` | ✅ Verified | ✅ Verified | `2,359,296 B` FD image (`DEBUG` ~220 KiB FV free, `RELEASE` ~530 KiB FV free) |
| **EL2 Boot (Hyper-V / VBS Prerequisite)** | `Platform/Radxa/CubieA7Z/`, `Platform/Radxa/CMA7/` | ✅ Verified | ✅ Verified | Windows boots at EL2 with Hyper-V hypervisor & VBS active on A7Z |
| **DRAM Sizing & `BOOT0` Parameter Writeback** | `Silicon/Allwinner/Drivers/SunxiDramParaDxe/` | ✅ Verified | ✅ Verified | Writes trained DRAM params + checksum back at `ReadyToBoot`; cold boot-to-ATF cut from `14.0 s` to `4.3 s` on A7Z; auto-skips FEL boots & mismatched tables |
| **ARM GICv3 & Generic Timer (FDT-driven)** | `Silicon/Common/Library/FdtArmGicLib/`, `FdtArmTimerLib/` | ✅ Verified | ✅ Verified | Parses GIC distributor/redistributor and arch timer interrupts from DTB |
| **Clock Control Unit (CCU) & CPU PLL** | `Silicon/Allwinner/Drivers/SunxiCcuDxe/`, `Sun60iCpuPllDxe/`, `A733CcuDataLib/` | ✅ Verified | ✅ Verified | Configures A733 big/little CPU clusters (2× A76 + 6× A55) and peripheral clocks |
| **Pinctrl / GPIO Mux** | `Silicon/Allwinner/Drivers/SunxiPinctrlDxe/`, `A733PinctrlDataLib/` | ✅ Verified | ✅ Verified | Applies FDT pinctrl states for UART, SD/eMMC, I2C, PCIe, HDMI, USB |
| **Power Domain Controller (PCK / PPU)** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iPckDxe/`, `ArmPpuLib/` | ✅ Verified | ✅ Verified | Brings up SoC power domains required during UEFI boot |
| **Watchdog & System Reset** | `Silicon/Allwinner/Drivers/SunxiWatchdogDxe/`, `SunxiWdtResetSystemLib/` | ✅ Verified | ✅ Verified | Supports warm/cold reset via PSCI and sunxi watchdog fallback |
| **Hardware RNG (Crypto Engine)** | `Silicon/Allwinner/Drivers/SunxiCeRngDxe/` | ✅ Verified | ✅ Verified | Exposes `EFI_RNG_PROTOCOL` backed by Allwinner CE hardware TRNG |
| **SMBIOS from Device Tree** | `Silicon/Common/Drivers/SmbiosDtDxe/`, `SunxiSmbiosPlatformLib/` | ✅ Verified | ✅ Verified | Populates Type 0/1/2/3/4/16/17/19 SMBIOS tables for Windows |
| **PSCI Probe Utility** | `Platform/Common/Application/PsciProbeApp/` | ✅ Verified | ✅ Verified | UEFI Shell utility to inspect PSCI features and CPU power states |
