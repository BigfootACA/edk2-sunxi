#!/usr/bin/env bash
# Put one sys_config.fex [dram_para*] section into an A733 BOOT0 head, in place,
# and recompute the head checksum.
#
# Usage: tools/boot0_dram.sh <sys_config.fex> <section> <boot0.bin>...
#
# Head layout (sun60iw2p1 BOOT0, confirmed by regenerating the Cubie A7Z
# BOOT0s byte for byte from their own sys_config.fex):
#   0x0c check_sum   sum of all 32-bit LE words over length @0x10, with
#                    check_sum taken as the stamp 0x5F0A6C39
#   0x38..0xb7       dram_clk, dram_type, dram_dx_odt, dram_dx_dri, dram_ca_dri,
#                    dram_para0..2, dram_mr0..6, dram_mr11..14, dram_mr16,
#                    dram_mr17, dram_mr22, dram_tpr0..3, dram_tpr6,
#                    dram_tpr10..14 (32 words)
# FES1 takes the same block from BOOT0 (tools/fel/sunxi_fel_boot.py).
#
# Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

die() { echo "boot0_dram.sh: $*" >&2; exit 1; }
[[ $# -ge 3 ]] || die "usage: $0 <sys_config.fex> <section> <boot0.bin>..."
fex=$1 section=$2
shift 2

KEYS="dram_clk dram_type dram_dx_odt dram_dx_dri dram_ca_dri dram_para0 dram_para1
dram_para2 dram_mr0 dram_mr1 dram_mr2 dram_mr3 dram_mr4 dram_mr5 dram_mr6 dram_mr11
dram_mr12 dram_mr13 dram_mr14 dram_mr16 dram_mr17 dram_mr22 dram_tpr0 dram_tpr1
dram_tpr2 dram_tpr3 dram_tpr6 dram_tpr10 dram_tpr11 dram_tpr12 dram_tpr13 dram_tpr14"
DRAM_START=$((0x38)) DRAM_END=$((0xb8)) STAMP=$((0x5F0A6C39))

put32() {   # file offset value
	local esc
	esc=$(printf '\\x%02x\\x%02x\\x%02x\\x%02x' $(($3 & 255)) $((($3 >> 8) & 255)) \
		$((($3 >> 16) & 255)) $((($3 >> 24) & 255)))
	printf '%b' "$esc" | dd of="$1" bs=1 seek="$2" conv=notrunc status=none
}
get32() { od -A n -t u4 -j "$2" -N 4 "$1" | tr -d ' '; }

block=$(awk -v s="[$section]" '$0 == s {f = 1; next} /^\[/ {f = 0} f && !/^;/ && NF' "$fex" |
	tr -d ' \t\r')
[[ -n $block ]] || die "no [$section] in $fex"

for boot0 in "$@"; do
	off=$DRAM_START
	for k in $KEYS; do
		v=$(printf '%s\n' "$block" | grep "^$k=" | head -1 | cut -d= -f2)
		[[ -n $v ]] || die "[$section] has no $k"
		put32 "$boot0" "$off" $((v))
		off=$((off + 4))
	done
	[[ $off -eq $DRAM_END ]] || die "internal: DRAM block ends at $off"

	len=$(get32 "$boot0" 16)
	[[ $len -gt 0 && $len -le $(stat -c %s "$boot0") && $((len % 4)) -eq 0 ]] ||
		die "$boot0: bad head length $len"
	put32 "$boot0" 12 "$STAMP"
	sum=$(od -A n -v -t u4 -N "$len" "$boot0" | tr -s ' ' '\n' |
		awk 'NF { s = (s + $1) % 4294967296 } END { printf "%.0f", s }')
	put32 "$boot0" 12 "$sum"
	printf '  %s: [%s], checksum 0x%08x\n' "${boot0##*/}" "$section" "$sum"
done
