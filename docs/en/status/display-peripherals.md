# Display, Buses, Power & Network Status Matrix

> English | [中文](../../zh/status/display-peripherals.md)

Back to [README](../../../README.md).

## Feature & Driver Matrix

| Component | Source Path | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | Notes |
|---|---|---|---|---|
| **DE352 Display Engine & DW HDMI GOP** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iDisplayDxe/`, `Silicon/Synopsys/DesignWare/Library/DwHdmiLib/` | ✅ Verified | ✅ Verified | Brings up HDMI GOP framebuffer in UEFI and hands off cleanly to `sunxi_gpu` in Windows |
| **AXP8191 PMIC Regulators** | `Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/` | ✅ Verified | ✅ Verified | Drives power rails over S_TWI0 / I2C for storage, display, USB, and peripherals |
| **Fixed Regulators** | `Silicon/Common/Drivers/FixedRegulatorDxe/` | ✅ Verified | ✅ Verified | DT-driven GPIO fixed voltage regulators |
| **TWI / I2C Master** | `Silicon/Allwinner/Drivers/SunxiTwiDxe/` | ✅ Verified | ✅ Verified | Used by AXP PMIC, TCPCI Type-C, and EDID/DDC helpers |
| **PWM Controller** | `Silicon/Allwinner/Drivers/SunxiPwmDxe/` | ✅ Verified | ✅ Verified | Drives board PWM channels (fan/backlight) |
| **Real-Time Clock (RTC)** | `Silicon/Allwinner/Library/SunxiRtcLib/` | ✅ Verified | ✅ Verified | UEFI `GetTime`/`SetTime` and Windows `ACPI000E` writeback verified across warm reboots (no coin-cell battery on A7Z hardware) |
| **SCP / ARISC Mailbox** | `Silicon/Allwinner/Drivers/SunxiScpDxe/`, `Silicon/Allwinner/Application/SunxiScpTest/` | ✅ Verified | ✅ Verified | Communicates with Allwinner SCP firmware; includes `SunxiScpTest` UEFI app |
| **DesignWare GMAC Ethernet** | `Silicon/Allwinner/Drivers/SunxiGmacDxe/` | 🟡 Build-only | 🟡 Build-only | UEFI SNP network driver compiled; PXE/board validation pending |
| **GPU / RTL DMA Probe Apps** | `Silicon/Allwinner/Sun60i/A733/Application/A733GpuProbeApp/`, `Platform/Radxa/CMA7/RtlDmaTest/` | ✅ Verified | ✅ Verified | Diagnostic UEFI Shell apps for A733 PowerVR and CM-A7 RTL8125 DMA bring-up |
