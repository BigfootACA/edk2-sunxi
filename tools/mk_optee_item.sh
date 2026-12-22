#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Wrap an OP-TEE tee-raw.bin into the boot_package "optee" item the
# Allwinner vendor boot0 / BL31 expect.
#
#   mk_optee_item.sh <tee-raw.bin> <out optee.bin> [run_addr]
#
# Layout (run_addr defaults to 0x48200000, the BL32 base the A733 vendor
# BL31 maps as secure memory):
#   0x0000  0x14000400   AArch64 "b +0x1000". BL31 reads this first word
#                        at secureos_base to pick AArch64 EL1 entry.
#   0x0004  "optee\0\0\0"
#   0x0014  image length (head + core)
#   0x002c  run_addr     boot0 loads the item here and passes it to BL31
#                        as secureos_base (monitor head +0x18).
#   0x1000  tee-raw.bin, linked at run_addr + 0x1000 (CFG_TEE_LOAD_ADDR).
set -euo pipefail

[[ $# -ge 2 && $# -le 3 ]] || { echo "usage: $0 <tee-raw.bin> <out> [run_addr]" >&2; exit 2; }
raw=$1 out=$2 run=${3:-0x48200000}
head_size=0x1000

[[ -f $raw && -s $raw && ! $raw -ef $out ]] ||
	{ echo "expected a non-empty input file and a distinct output" >&2; exit 1; }
if [[ ! $run =~ ^(0[xX][0-9a-fA-F]{1,8}|[1-9][0-9]{0,9})$ ]] ||
	((run <= 0 || run > 0xffffffff - head_size)); then
	echo "invalid load address: $run" >&2
	exit 2
fi

le32() {
	local v=$(( $1 ))
	printf '%b' "$(printf '\\x%02x' $((v & 255)) $(((v >> 8) & 255)) $(((v >> 16) & 255)) $(((v >> 24) & 255)))"
}

raw_size=$(stat -c %s "$raw")
total=$(( head_size + raw_size ))
# boot0 reads whole 512-byte sectors; keep the item a multiple of 512.
total=$(( (total + 511) / 512 * 512 ))
((total <= 0xffffffff && total + run <= 0x100000000)) ||
	{ echo "payload exceeds the 32-bit load range" >&2; exit 1; }

tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
head -c $(( head_size )) /dev/zero > "$tmp"
le32 0x14000400 | dd of="$tmp" bs=1 seek=0 conv=notrunc status=none
printf 'optee\0\0\0' | dd of="$tmp" bs=1 seek=4 conv=notrunc status=none
le32 "$total" | dd of="$tmp" bs=1 seek=$((0x14)) conv=notrunc status=none
le32 "$run" | dd of="$tmp" bs=1 seek=$((0x2c)) conv=notrunc status=none
cat "$tmp" "$raw" > "$out"
truncate -s "$total" "$out"
printf '%s: %d bytes, run_addr %s, entry %#x\n' "$out" "$total" "$run" $(( run + head_size ))
