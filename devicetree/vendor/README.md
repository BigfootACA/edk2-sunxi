# Vendor device tree sources

These files are copied verbatim by `import.sh` from pinned commits. **Do not edit them.** Board changes go in `Platform/<Vendor>/<Board>/DeviceTree/*-uefi.dts`; board-independent additions go in `Platform/Common/DeviceTree/uefi-common.dtsi`.

| Path | Source | Commit |
|---|---|---|
| `sun60iw2p1/sun60iw2p1*.dtsi`, `include/dt-bindings/{clock,reset,power,display,spi}/…`, `gpio/sun4i-gpio.h` | [radxa/allwinner-bsp](https://github.com/radxa/allwinner-bsp) `cubie-aiot-v1.4.8`, `configs/linux-6.6/` | `65cfe558f1b1fee58e1f128378b98e3ac206500f` |
| `sun60iw2p1/radxa-cubie-a7z.dts` | [radxa/allwinner-device](https://github.com/radxa/allwinner-device) `device-a733-v1.4.8`, `configs/cubie_a7z/linux-6.6/board.dts` | `a0617d74ce3cd2f47961a31b3b199bba3628cbd2` |
| `include/dt-bindings/{gpio/gpio.h,interrupt-controller/*,phy/phy.h,thermal/thermal.h,usb/pd.h}` | [torvalds/linux](https://github.com/torvalds/linux) | `v6.6` |

## Licenses

Each file keeps its original SPDX header: GPL-2.0(+), (GPL-2.0+ OR MIT), (GPL-2.0 OR BSD-2-Clause), and so on. These files are only used to build the DTB data that ships inside the firmware. They are not linked into any edk2 code.

## Things to know about the vendor binding

- The UART node is `allwinner,uart-v100` and has no `reg-shift`/`reg-io-width`. `SunxiSerialPortHookLib` treats it as a DW 8250 (stride 4, 32-bit).
- `/memory` is a 512 MB placeholder. Firmware fixes it up with the DRAM size that BOOT0 reports.
- There is no `/chosen/stdout-path`. `uefi-common.dtsi` adds it.
- `/chosen` carries vendor u-boot bootargs and initrd/seed placeholders. `SunxiFdtPlatformDxe` removes them before handing the DT to the OS.
