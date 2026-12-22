#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Fetch the vendor boot0 / boot_package blobs for a board from its .deb.
#
#   VENDOR_DEB_URL=... VENDOR_DEB_SHA256=... fetch_vendor.sh <board> <dest>
#
# <board> is the directory name below usr/lib/u-boot/ inside the package.
# Copies boot0_*.bin and boot_package.fex into <dest> and unpacks the package
# into <dest>/package/ (items + package.cfg). The download is cached in
# $VENDOR_CACHE_DIR (default: ~/.cache/edk2-sunxi) and checked against the
# sha256; re-running with the same inputs is a no-op.
set -euo pipefail

die() {
	echo "${0##*/}: $*" >&2
	exit 1
}

[[ $# -eq 2 ]] || die "usage: VENDOR_DEB_URL=... VENDOR_DEB_SHA256=... ${0##*/} <board> <dest>"
board=$1 dest=$2
: "${VENDOR_DEB_URL:?VENDOR_DEB_URL is not set}"
: "${VENDOR_DEB_SHA256:?VENDOR_DEB_SHA256 is not set}"
[[ $board =~ ^[A-Za-z0-9._-]+$ ]] || die "invalid board directory name: $board"
for tool in curl ar tar sha256sum python3; do
	command -v "$tool" >/dev/null || die "missing required tool: $tool"
done

tools=$(dirname "$(realpath "$0")")
cache=${VENDOR_CACHE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/edk2-sunxi}
deb=$cache/$(basename "${VENDOR_DEB_URL%%\?*}")
stamp=$dest/.vendor-stamp
want="$board $VENDOR_DEB_SHA256"

if [[ -f $stamp && $(<"$stamp") == "$want" && -f $dest/boot_package.fex &&
	-f $dest/package/package.cfg ]]; then
	echo "vendor blobs for $board are up to date in $dest"
	exit 0
fi

sha_ok() { [[ -f $1 ]] && [[ $(sha256sum <"$1") == "$VENDOR_DEB_SHA256  -" ]]; }

mkdir -p "$cache" "$dest"
if ! sha_ok "$deb"; then
	echo "downloading $VENDOR_DEB_URL"
	curl -fL --retry 3 -o "$deb.part" "$VENDOR_DEB_URL"
	mv "$deb.part" "$deb"
	sha_ok "$deb" || die "sha256 mismatch for $deb (expected $VENDOR_DEB_SHA256)"
fi

members=$(ar t "$deb")
member=$(grep -m1 '^data\.tar' <<<"$members") || die "no data.tar.* member in $deb"
case $member in
data.tar.xz) decompress=(xz -dc) ;;
data.tar.zst) decompress=(zstd -dc) ;;
data.tar.gz) decompress=(gzip -dc) ;;
data.tar.bz2) decompress=(bzip2 -dc) ;;
data.tar) decompress=(cat) ;;
*) die "unsupported archive member: $member" ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ar p "$deb" "$member" | "${decompress[@]}" |
	tar -x -f - --wildcards -C "$work" "*usr/lib/u-boot/$board/*"
src=$work/usr/lib/u-boot/$board
[[ -d $src ]] || die "$board not found under usr/lib/u-boot/ in $deb"
[[ -f $src/boot_package.fex ]] || die "boot_package.fex missing for $board"
compgen -G "$src/boot0_*.bin" >/dev/null || die "no boot0_*.bin for $board"

cp "$src"/boot0_*.bin "$src/boot_package.fex" "$dest/"
rm -rf "$dest/package"
python3 "$tools/sunxi_package.py" unpack "$dest/boot_package.fex" "$dest/package"
echo "$want" >"$stamp"
echo "vendor blobs for $board installed in $dest"
