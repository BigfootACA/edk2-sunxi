#!/usr/bin/env bash
# Import the vendor (Allwinner/Radxa BSP) device tree sources used to build
# the firmware DTBs. Files are copied verbatim from pinned commits; local
# changes belong in Platform/*/DeviceTree/*-uefi.dts, never here.
#
# Usage: devicetree/vendor/import.sh        (re-run after bumping a pin)
#
# Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail

DEST=$(cd "$(dirname "$0")" && pwd)

# --- pins -------------------------------------------------------------------
BSP_REPO=radxa/allwinner-bsp            # branch cubie-aiot-v1.4.8
BSP_REF=65cfe558f1b1fee58e1f128378b98e3ac206500f
DEVICE_REPO=radxa/allwinner-device      # branch device-a733-v1.4.8
DEVICE_REF=a0617d74ce3cd2f47961a31b3b199bba3628cbd2
LINUX_REPO=torvalds/linux               # generic dt-bindings headers
LINUX_REF=v6.6

fetch() {   # repo ref path dest
  local url="https://raw.githubusercontent.com/$1/$2/$3"
  mkdir -p "$(dirname "$4")"
  curl -fsSL --retry 5 --retry-delay 3 --retry-all-errors "$url" -o "$4.tmp"
  mv "$4.tmp" "$4"
  echo "  $3 -> ${4#"$DEST"/}"
}

echo "sun60iw2p1 (A733) SoC from $BSP_REPO@$BSP_REF"
for f in sun60iw2p1.dtsi sun60iw2p1-cpu-vf.dtsi; do
  fetch "$BSP_REPO" "$BSP_REF" "configs/linux-6.6/$f" "$DEST/sun60iw2p1/$f"
done
for f in clock/sun60iw2-ccu.h clock/sun60iw2-cpupll-ccu.h clock/sun60iw2-r-ccu.h \
         clock/sun60iw2-rtc.h clock/sunxi-ccu.h display/sunxi-lcd.h \
         gpio/sun4i-gpio.h power/sun60iw2-power.h reset/sun60iw2-ccu.h \
         reset/sun60iw2-r-ccu.h spi/sunxi-spi.h; do
  fetch "$BSP_REPO" "$BSP_REF" "include/dt-bindings/$f" "$DEST/include/dt-bindings/$f"
done

echo "Boards from $DEVICE_REPO@$DEVICE_REF"
#        vendor config dir    -> our board file name
for b in cubie_a7z:radxa-cubie-a7z cm_a73_rpi_cm5_io:radxa-cm-a7; do
  fetch "$DEVICE_REPO" "$DEVICE_REF" "configs/${b%%:*}/linux-6.6/board.dts" \
        "$DEST/sun60iw2p1/${b##*:}.dts"
done

echo "Generic bindings from $LINUX_REPO@$LINUX_REF"
for f in gpio/gpio.h interrupt-controller/arm-gic.h interrupt-controller/irq.h \
         phy/phy.h thermal/thermal.h usb/pd.h; do
  fetch "$LINUX_REPO" "$LINUX_REF" "include/dt-bindings/$f" "$DEST/include/dt-bindings/$f"
done
