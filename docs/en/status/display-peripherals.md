# Display, Buses, Power & Network Status Matrix

> English | [中文](../../zh/status/display-peripherals.md)

Back to [README](../../../README.md).

## Feature & Driver Matrix

| Component | Source Path | A7Z (`sun60iw2`) | CM-A7 (`sun60iw2`) | A7A (`sun60iw2`) | Notes |
|---|---|---|---|---|---|
| **DE352 Display Engine, DW HDMI & MIPI-DSI GOP** | `Silicon/Allwinner/Sun60i/Drivers/Sun60iDisplayDxe/`, `Silicon/Synopsys/DesignWare/Library/DwHdmiLib/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | Brings up HDMI or overlay-enabled MIPI-DSI GOP framebuffer in UEFI and hands off cleanly to `sunxi_gpu` in Windows |
| **AXP8191 PMIC Regulators** | `Silicon/XPowers/Axp/Drivers/AxpRegulatorDxe/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | Drives power rails over S_TWI0 / I2C for storage, display, USB, and peripherals |
| **Fixed Regulators** | `Silicon/Common/Drivers/FixedRegulatorDxe/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | DT-driven GPIO fixed voltage regulators |
| **TWI / I2C Master** | `Silicon/Allwinner/Drivers/SunxiTwiDxe/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | Used by AXP PMIC, TCPCI Type-C, EDID/DDC, GT911 touch, and CSI sensor probing |
| **PWM Controller** | `Silicon/Allwinner/Drivers/SunxiPwmDxe/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | Drives board PWM channels (fan/backlight) |
| **Real-Time Clock (RTC)** | `Silicon/Allwinner/Library/SunxiRtcLib/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | UEFI `GetTime`/`SetTime` and Windows `ACPI000E` writeback verified across warm reboots (no coin-cell battery on A7Z hardware) |
| **SCP / ARISC Mailbox** | `Silicon/Allwinner/Drivers/SunxiScpDxe/`, `Silicon/Allwinner/Application/SunxiScpTest/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | Communicates with Allwinner SCP firmware; includes `SunxiScpTest` UEFI app |
| **DesignWare GMAC Ethernet** | `Silicon/Allwinner/Drivers/SunxiGmacDxe/`, `AcpiDtDxe/Drivers/SunxiGmac.c` | 🟡 N/A (no GMAC) | 🟡 Board-dep | 🚧 Bring-up | UEFI SNP network driver + `RADXA400` handoff for `sunxi_gmac` (onboard GbE on Cubie A7A) |
| **GPU / RTL DMA Probe Apps** | `Silicon/Allwinner/Sun60i/A733/Application/A733GpuProbeApp/`, `Platform/Radxa/CMA7/RtlDmaTest/` | ✅ Verified | ✅ Verified | 🚧 Bring-up | Diagnostic UEFI Shell apps for A733 PowerVR and CM-A7 RTL8125 DMA bring-up |
