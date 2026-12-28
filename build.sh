#!/usr/bin/env bash
# Build edk2-sunxi firmware and package it for every boot medium of a board.
#
#   ./build.sh -d <board> [-r DEBUG|RELEASE|NOOPT] [-t GCC] [-j N]
#              [--skip-vendor] [--no-optee] [--clean] [-- <extra edk2 build args>]
#   ./build.sh -l                      list boards
#
# Output: out/<board>/
#   <PLATFORM>_EFI.fd       raw FD (= the "u-boot" item of the boot package)
#   optee.bin               OP-TEE BL32 (StMM + fTPM, "optee" item of package)
#   boot_package.fex        vendor package with u-boot FD and optee embedded
#   boot0_*.bin             vendor BOOT0 per medium
#   <medium>.img            media images (see tools/sunxi_media.py)
#   flash.sh, fel/          media writer and USB (FEL) loader
#   fmp_version             firmware version number (tools/sunxi_capsule.py)
#
# Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

ROOT=$(cd "$(dirname "$0")" && pwd)
TARGET=DEBUG
TOOLCHAIN=GCC
JOBS=$(nproc)
BOARD=
SKIP_VENDOR=0
WITH_OPTEE=1
CLEAN=0
EXTRA_ARGS=()

die() { echo "build.sh: $*" >&2; exit 1; }
log() { printf '\n==> %s\n' "$*"; }

usage() {
	sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'
	exit "${1:-0}"
}

list_boards() {
	for c in "$ROOT"/configs/*.conf; do basename "$c" .conf; done
	exit 0
}

while [[ $# -gt 0 ]]; do
	case $1 in
	-d | --device) BOARD=$2; shift 2 ;;
	-r | --release) TARGET=$2; shift 2 ;;
	-t | --toolchain) TOOLCHAIN=$2; shift 2 ;;
	-j | --jobs) JOBS=$2; shift 2 ;;
	--skip-vendor) SKIP_VENDOR=1; shift ;;
	--no-optee) WITH_OPTEE=0; shift ;;
	--clean) CLEAN=1; shift ;;
	-l | --list) list_boards ;;
	-h | --help) usage ;;
	--) shift; EXTRA_ARGS=("$@"); break ;;
	*) usage 2 ;;
	esac
done

[[ -n $BOARD ]] || usage 2
[[ $BOARD =~ ^[a-zA-Z0-9][a-zA-Z0-9_-]*$ ]] || die "invalid board name (see -l)"
[[ -f $ROOT/configs/$BOARD.conf ]] || die "unknown board '$BOARD' (see -l)"
# shellcheck source=/dev/null
source "$ROOT/configs/$BOARD.conf"
# shellcheck source=/dev/null
source "$ROOT/configs/soc/$SOC.conf"

OUT=$ROOT/out/$BOARD
VENDOR=$ROOT/misc/vendor/$BOARD
BUILD_DIR=$ROOT/Build/$PLATFORM_NAME/${TARGET}_$TOOLCHAIN

#
# Toolchain and sources
#
export GCC_AARCH64_PREFIX=${GCC_AARCH64_PREFIX:-aarch64-linux-gnu-}
for t in "${GCC_AARCH64_PREFIX}gcc" dtc python3 make; do
	command -v "$t" >/dev/null || die "missing tool: $t"
done
[[ -f $ROOT/edk2/edksetup.sh ]] ||
	die "edk2 submodule missing: git submodule update --init --recursive"
[[ -f $ROOT/edk2/MdePkg/Library/BaseFdtLib/libfdt/libfdt/fdt.h ]] ||
	die "edk2 submodules missing: (cd edk2 && git submodule update --init)"
# patches/<submodule path, / as ->/*.patch, applied once (skipped when already in).
bash "$ROOT/scripts/patch.sh" || die "applying patches/ failed"

if [[ $CLEAN -eq 1 ]]; then
	log "Cleaning $ROOT/Build/$PLATFORM_NAME and $OUT"
	rm -rf "$ROOT/Build/$PLATFORM_NAME" "$OUT"
fi

export WORKSPACE=$ROOT
export PACKAGES_PATH=$ROOT:$ROOT/edk2
export EDK_TOOLS_PATH=$ROOT/edk2/BaseTools

if [[ ! -x $EDK_TOOLS_PATH/Source/C/bin/GenFv ]]; then
	log "Building BaseTools"
	# Newer host compilers warn on BaseTools code; do not make that fatal.
	make -C "$EDK_TOOLS_PATH" -j"$JOBS" EXTRA_OPTFLAGS=-Wno-error >/dev/null
fi

set --  # sourced scripts see our positional parameters; EXTRA_ARGS holds them
set +u  # edksetup.sh relies on unset variables
# shellcheck source=/dev/null
source "$ROOT/edk2/edksetup.sh" >/dev/null
set -u

#
# Firmware
#
# Version tags only: the rolling "dev" release tag says nothing.
FIRMWARE_VER=$(git -C "$ROOT" describe --tags --match 'v[0-9]*' --always 2>/dev/null || echo dev)
if [[ "$FIRMWARE_VER" != "dev" ]] && \
	[[ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no --ignore-submodules=dirty 2>/dev/null)" ]]; then
	FIRMWARE_VER="${FIRMWARE_VER}-dirty"
fi
# Numeric version (FirmwareRevision, FMP/ESRT version and lowest supported
# version of the boot package FMP); the rule is in sunxi_capsule.py.
FIRMWARE_REVISION=$(python3 "$ROOT/tools/sunxi_capsule.py" version)
log "Building $PLATFORM_NAME ($TARGET, $TOOLCHAIN, $FIRMWARE_VER, $FIRMWARE_REVISION)"
# BaseTools lists only the top-level .dts as a dependency of each .dtb.
# BaseTools can skip the module entirely if only the output timestamp
# changes. Refresh the top-level input when a shared include has changed.
if [[ $SOC == a733 ]]; then
	opp_include=$ROOT/Silicon/Allwinner/Sun60i/A733/DeviceTree/a733-uefi-opps.dtsi
	for blob in "$BUILD_DIR/AARCH64/${DSC_FILE%/*}/DeviceTree"/*/OUTPUT/"$BOARD-uefi.dtb"; do
		if [[ -f $blob && $opp_include -nt $blob ]]; then
			log "Rebuilding ${blob##*/} for updated UEFI OPPs"
			touch -c "$ROOT/${DSC_FILE%/*}/DeviceTree/$BOARD-uefi.dts"
		fi
	done
fi
# Compile runtime device tree overlays (.dtso -> .dtbo) packed into FvMain.
OVERLAY_SRC_DIR=$ROOT/Platform/Radxa/Overlays
if [[ -d $OVERLAY_SRC_DIR ]]; then
	OVERLAY_OUT_DIR=$BUILD_DIR/Overlays
	mkdir -p "$OVERLAY_OUT_DIR"
	shopt -s nullglob
	for dtso in "$OVERLAY_SRC_DIR"/*.dtso; do
		base=$(basename "$dtso" .dtso)
		dtbo=$OVERLAY_OUT_DIR/$base.dtbo
		if [[ ! -f $dtbo || $dtso -nt $dtbo ]]; then
			cpp -nostdinc -undef -x assembler-with-cpp \
				-I "$ROOT/devicetree/vendor/include" \
				-I "$ROOT/Silicon/Common/Include" \
				"$dtso" | dtc -@ -I dts -O dtb \
				-Wno-unit_address_vs_reg -Wno-reg_format -Wno-avoid_default_addr_size \
				-Wno-graph_port -Wno-graph_endpoint -o "$dtbo" -
		fi
	done
	shopt -u nullglob
fi
build -a AARCH64 -t "$TOOLCHAIN" -b "$TARGET" -n "$JOBS" \
	-p "$DSC_FILE" -D FIRMWARE_VER="$FIRMWARE_VER" -D FIRMWARE_REVISION="$FIRMWARE_REVISION" \
	"${EXTRA_ARGS[@]}"

mkdir -p "$OUT"
FD=$OUT/${PLATFORM_NAME}_EFI.fd
cp "$BUILD_DIR/FV/SUNXI_EFI.fd" "$FD"
python3 "$ROOT/tools/sunxi_fd_post.py" check "$FD"
# A --skip-vendor build updates the FD but leaves any old boot package.
# Bind the revision to this FD so a later capsule cannot mix the two.
fd_hash=$(sha256sum < "$FD")
printf '%s %s\nfd-sha256=%s\n' "$FIRMWARE_REVISION" "$FIRMWARE_VER" "${fd_hash%% *}" >"$OUT/fmp_version.tmp"
mv -f "$OUT/fmp_version.tmp" "$OUT/fmp_version"
# The FV normally includes this driver. Also provide the standalone copy
# used by builds with -D ACPI_DT_DXE_ON_DISK.
cp "$BUILD_DIR/AARCH64/AcpiDtDxe.efi" "$OUT/AcpiDtDxe.efi"

#
# OP-TEE BL32 (StandaloneMM + Microsoft reference fTPM 2.0)
#
OPTEE_ITEM=
if [[ $WITH_OPTEE -eq 1 && -n ${OPTEE_PLATFORM_FLAVOR:-} ]]; then
	for sub in optee_os optee_ftpm ms-tpm-20-ref; do
		[[ -e $ROOT/$sub/.git ]] ||
			die "$sub submodule missing (run: git submodule update --init, or pass --no-optee)"
	done
	log "Building StandaloneMM (SunxiStandaloneMm.dsc)"
	build -a AARCH64 -t "$TOOLCHAIN" -b RELEASE -n "$JOBS" \
		-p Platform/Common/StandaloneMm/SunxiStandaloneMm.dsc
	STMM_FD=$ROOT/Build/SunxiStandaloneMm/RELEASE_${TOOLCHAIN}/FV/BL32_AP_MM.fd
	[[ -s $STMM_FD ]] || die "missing StandaloneMM output: $STMM_FD"

	OPTEE_BUILD=$ROOT/Build/Optee/$SOC_CHIP
	mkdir -p "$OPTEE_BUILD"
	optee_core=(
		-C "$ROOT/optee_os" "-j$JOBS" "O=$OPTEE_BUILD/optee"
		"PLATFORM=${OPTEE_PLATFORM:-sunxi}"
		"PLATFORM_FLAVOR=$OPTEE_PLATFORM_FLAVOR"
		CFG_ARM64_core=y
		"CROSS_COMPILE64=$GCC_AARCH64_PREFIX"
		"CROSS_COMPILE_core=$GCC_AARCH64_PREFIX"
		ta-targets=ta_arm64
		CFG_FTPM_CRB=y CFG_FTPM_CRB_NV_DEFERRED=y
		CFG_REE_FS=y CFG_RPMB_FS=n
	)
	log "Building OP-TEE core TA dev kit ($OPTEE_PLATFORM_FLAVOR)"
	make "${optee_core[@]}"
	log "Building Microsoft reference fTPM 2.0 TA"
	make -C "$ROOT/optee_ftpm" "-j$JOBS" \
		"CROSS_COMPILE=$GCC_AARCH64_PREFIX" \
		"TA_DEV_KIT_DIR=$OPTEE_BUILD/optee/export-ta_arm64" \
		"CFG_MS_TPM_20_REF=$ROOT/ms-tpm-20-ref" \
		CFG_FTPM_TA_TEE_STORAGE_ID=TEE_STORAGE_PRIVATE_REE \
		CFG_FTPM_NV_DEFER_CRB=y \
		"O=$OPTEE_BUILD/ftpm"
	FTPM_TA=$OPTEE_BUILD/ftpm/bc50d971-d4c9-42c4-82cb-343fb7f37896.stripped.elf
	[[ -s $FTPM_TA ]] || die "missing fTPM TA output: $FTPM_TA"

	log "Embedding fTPM early TA + StMM into OP-TEE BL32"
	make "${optee_core[@]}" \
		CFG_EARLY_TA=y \
		"EARLY_TA_PATHS=$FTPM_TA" \
		"CFG_STMM_PATH=$STMM_FD"
	OPTEE_ITEM=$OUT/optee.bin
	bash "$ROOT/tools/mk_optee_item.sh" "$OPTEE_BUILD/optee/core/tee-raw.bin" "$OPTEE_ITEM"
fi

#
# Packaging
#
if [[ $SKIP_VENDOR -eq 1 ]]; then
	log "Skipping vendor packaging (--skip-vendor); FD is $FD"
	exit 0
fi

log "Fetching vendor BOOT0/BL31/SCP"
VENDOR_DEB_URL=$VENDOR_DEB_URL VENDOR_DEB_SHA256=$VENDOR_DEB_SHA256 \
	"$ROOT/tools/fetch_vendor.sh" "$VENDOR_BOARD_DIR" "$VENDOR"

log "Creating boot_package.fex"
python3 "$ROOT/tools/sunxi_package.py" swap --item u-boot --file "$FD" \
	-o "$OUT/boot_package.fex" "$VENDOR/boot_package.fex"
if [[ -n $OPTEE_ITEM ]]; then
	python3 "$ROOT/tools/sunxi_package.py" swap --item optee --file "$OPTEE_ITEM" --add \
		-o "$OUT/boot_package.fex" "$OUT/boot_package.fex"
fi
python3 "$ROOT/tools/sunxi_package.py" verify "$OUT/boot_package.fex"
cp "$VENDOR"/boot0_*.bin "$OUT/"
if [[ -n ${BOOT0_DRAM_FEX_URL:-} ]]; then
	# Board without its own vendor BOOT0: put its DRAM parameters into the
	# borrowed ones (configs/<board>.conf says why).
	log "DRAM parameters [$BOOT0_DRAM_SECTION] into BOOT0"
	fex=$VENDOR/sys_config.fex
	if ! echo "$BOOT0_DRAM_FEX_SHA256  $fex" | sha256sum -c --quiet 2>/dev/null; then
		curl -fsSL --retry 3 -o "$fex" "$BOOT0_DRAM_FEX_URL"
		echo "$BOOT0_DRAM_FEX_SHA256  $fex" | sha256sum -c --quiet ||
			die "sys_config.fex sha256 mismatch"
	fi
	bash "$ROOT/tools/boot0_dram.sh" "$fex" "$BOOT0_DRAM_SECTION" "$OUT"/boot0_*.bin
fi
# Keep the writer self-contained when the output directory is copied.
mkdir -p "$OUT/sunxi"
cp "$ROOT/tools/flash.sh" "$ROOT/tools/sunxi_media.py" "$OUT/"
cp "$ROOT"/tools/sunxi/*.py "$OUT/sunxi/"

for media in $BOOT_MEDIA; do
	case $media in
	sd | emmc) boot0=boot0_sdcard.bin ;;
	ufs) boot0=boot0_ufs.bin ;;
	spinor) boot0=boot0_spinor.bin ;;
	usb)
		log "USB (FEL) loader"
		mkdir -p "$OUT/fel"
		cp "$ROOT"/tools/fel/*.{py,S,md} "$OUT/fel/"
		if [[ -n ${FES1_URL:-} ]]; then
			curl -fsSL --retry 3 -o "$OUT/fel/fes1.bin" "$FES1_URL"
			echo "$FES1_SHA256  $OUT/fel/fes1.bin" | sha256sum -c --quiet ||
				die "fes1 sha256 mismatch"
		fi
		cp "$VENDOR"/package/* "$OUT/fel/"
		[[ -n $OPTEE_ITEM ]] && cp "$OPTEE_ITEM" "$OUT/fel/optee.bin"
		continue
		;;
	*) die "unknown boot medium '$media' in configs/$BOARD.conf" ;;
	esac
	[[ -f $OUT/$boot0 ]] || { echo "  $media: no $boot0 from vendor, skipped"; continue; }
	log "Image for $media"
	python3 "$ROOT/tools/sunxi_media.py" build --media "$media" --boot0 "$OUT/$boot0" \
		--package "$OUT/boot_package.fex" -o "$OUT/$media.img" \
		${SPINOR_SIZE:+--spinor-size "$SPINOR_SIZE"}
done

log "Done: $OUT"
ls -l "$OUT"
