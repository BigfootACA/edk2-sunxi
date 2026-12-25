#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Write boot0 and boot_package to boot media at the vendor offsets.
#
#   flash.sh [-y] [-f] <sd|emmc|ufs> <device> <outdir>
#   flash.sh [-y] spinor <mtd> <outdir>
#
#   -y  do not ask    -f  write even over a partition (destroys it)
#
# <outdir> holds the vendor-named files (boot0_sdcard.bin | boot0_ufs.bin |
# boot0_spinor.bin, and boot_package.fex); override with BOOT0=... PACKAGE=...
# The files are written individually, so the rest of the media (partition
# table, partitions) is left alone; a disk with a partition in the way is
# refused. Offsets come from tools/sunxi/media.py.
set -euo pipefail

usage() {
	echo "usage: ${0##*/} [-y] [-f] <sd|emmc|ufs> <device> <outdir>" >&2
	echo "       ${0##*/} [-y] spinor </dev/mtdN> <outdir>" >&2
	exit 2
}
die() {
	echo "${0##*/}: $*" >&2
	exit 1
}

assume_yes=0
force=0
while getopts yfh opt; do
	case $opt in
	y) assume_yes=1 ;;
	f) force=1 ;;
	*) usage ;;
	esac
done
shift $((OPTIND - 1))
[[ $# -eq 3 ]] || usage
media=$1 dev=$2 outdir=$3
case $media in sd | emmc | ufs | spinor) ;; *) usage ;; esac

tools=$(dirname "$(realpath "$0")")
media_py=$tools/sunxi_media.py
[[ -f $media_py ]] || media_py=$tools/components/sunxi_media.py
[[ -f $media_py ]] || die "sunxi_media.py not found near $tools"
read -r boot0_name boot0_sector package_name package_sector < <(
	python3 "$media_py" layout --media "$media" --porcelain)
if [[ -n ${BOOT0:-} ]]; then
	boot0=$BOOT0
elif [[ -f $outdir/$boot0_name ]]; then
	boot0=$outdir/$boot0_name
else
	boot0=$outdir/components/$boot0_name
fi
if [[ -n ${PACKAGE:-} ]]; then
	package=$PACKAGE
elif [[ -f $outdir/$package_name ]]; then
	package=$outdir/$package_name
else
	package=$outdir/components/$package_name
fi
[[ -f $boot0 ]] || die "boot0 not found: $boot0"
[[ -f $package ]] || die "package not found: $package"
python3 "$media_py" check --media "$media" \
	--boot0 "$boot0" --package "$package" >/dev/null

if [[ $media == spinor ]]; then
	mtd=$(basename "$dev")
	[[ $mtd =~ ^mtd[0-9]+$ && -c $dev ]] ||
		die "$dev is not an MTD character device (/dev/mtdN)"
	erase_size=$(<"/sys/class/mtd/$mtd/erasesize")
	flash_size=$(<"/sys/class/mtd/$mtd/size")
	end=$((package_sector * 512 + $(stat -c %s "$package")))
	((end <= flash_size)) || die "package ends at $end, beyond the $flash_size-byte flash"
	erase_blocks=$(((end + erase_size - 1) / erase_size))
	conv=notrunc # mtd char devices write through; fsync is not supported
else
	[[ -b $dev || -f $dev ]] || die "$dev is neither a block device nor a regular file"
	[[ ! -e /sys/class/block/$(basename "$dev")/partition ]] ||
		die "$dev is a partition; give the whole disk (boot0 sits before the first partition)"
	if ((!force)); then
		if [[ -b $dev ]] && command -v findmnt >/dev/null && findmnt -rn -S "$dev" >/dev/null; then
			die "$dev is mounted as a whole; nothing written (-f overrides)"
		fi
		python3 "$media_py" check --media "$media" --boot0 "$boot0" \
			--package "$package" --device "$dev" >/dev/null ||
			die "$dev: nothing written (-f overrides)"
	fi
	conv=notrunc,fsync
fi

echo "media:   $media -> $dev"
echo "boot0:   $boot0 -> sector $boot0_sector"
echo "package: $package -> sector $package_sector"
[[ $media != spinor ]] || echo "erase:   $erase_blocks x $erase_size-byte blocks from offset 0"
if [[ -b $dev ]] && command -v lsblk >/dev/null; then
	lsblk -o NAME,SIZE,MODEL,MOUNTPOINTS "$dev" || true
fi
if ((!assume_yes)); then
	read -r -p "Write to $dev? [y/N] " answer
	[[ $answer == [yY] || $answer == [yY][eE][sS] ]] || die "aborted"
fi

if [[ $media == spinor ]]; then
	flash_erase "$dev" 0 "$erase_blocks"
fi
dd if="$boot0" of="$dev" bs=512 seek="$boot0_sector" conv="$conv"
dd if="$package" of="$dev" bs=512 seek="$package_sector" conv="$conv"
[[ $media == spinor ]] || sync "$dev"
echo "done"
