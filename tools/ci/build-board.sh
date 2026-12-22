#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build one edk2-sunxi board target (with OP-TEE + ccache) and verify all outputs.
set -euo pipefail

board="${1:?Usage: build-board.sh <board> [DEBUG|RELEASE]}"
target="${2:-RELEASE}"

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"

if command -v ccache >/dev/null 2>&1; then
    ccache_bin="/tmp/ccache-bin"
    mkdir -p "$ccache_bin"
    ccache_exe="$(command -v ccache)"
    for tool in gcc g++ cc c++ aarch64-linux-gnu-gcc aarch64-linux-gnu-g++; do
        if command -v "$tool" >/dev/null 2>&1; then
            ln -sf "$ccache_exe" "$ccache_bin/$tool"
        fi
    done
    export PATH="$ccache_bin:$PATH"
    ccache -z || true
fi

echo "::group::Build $board ($target) with OP-TEE"
./build.sh -d "$board" -r "$target" -j "$(nproc)"
echo "::endgroup::"

if command -v ccache >/dev/null 2>&1; then
    echo "::group::ccache statistics"
    ccache -s || true
    echo "::endgroup::"
fi

out_dir="out/$board"
fd_path=$(find "$out_dir" -maxdepth 1 -name '*_EFI.fd' | head -n 1)
if [[ -z "$fd_path" || ! -f "$fd_path" ]]; then
    echo "::error::Missing *_EFI.fd in $out_dir"
    exit 1
fi

if [[ ! -s "$out_dir/optee.bin" ]]; then
    echo "::error::Missing OP-TEE BL32 payload $out_dir/optee.bin"
    exit 1
fi

echo "::group::Verify $board outputs"
python3 tools/sunxi_fd_post.py check "$fd_path"
python3 tools/sunxi_package.py verify "$out_dir/boot_package.fex"
pkg_info=$(python3 tools/sunxi_package.py info "$out_dir/boot_package.fex")
echo "$pkg_info"
if ! grep -qE '^\s*[0-9]+\s+optee\s+' <<<"$pkg_info"; then
    echo "::error::boot_package.fex is missing embedded optee item"
    exit 1
fi

for medium in sd emmc ufs spinor; do
    case "$medium" in
        sd | emmc) boot0="$out_dir/boot0_sdcard.bin" ;;
        ufs) boot0="$out_dir/boot0_ufs.bin" ;;
        spinor) boot0="$out_dir/boot0_spinor.bin" ;;
    esac
    if [[ ! -f "$boot0" ]]; then
        echo "::error::Missing $boot0 in $out_dir"
        exit 1
    fi
    if [[ ! -s "$out_dir/${medium}.img" ]]; then
        echo "::error::Missing dd-flashable image $out_dir/${medium}.img"
        exit 1
    fi
    python3 tools/sunxi_media.py check \
        --media "$medium" \
        --boot0 "$boot0" \
        --package "$out_dir/boot_package.fex"
done

if [[ "$board" == "radxa-cubie-a7z" && -d "misc/vendor/$board" ]]; then
    SUNXI_VENDOR_DIR="misc/vendor/$board" \
        python3 -I -m unittest discover -s tools/tests -v
fi
mkdir -p "$out_dir/licenses"
cp -f edk2/License.txt "$out_dir/licenses/LICENSE.edk2"
cp -f optee_os/LICENSE "$out_dir/licenses/LICENSE.optee_os"
cp -f optee_ftpm/LICENSE "$out_dir/licenses/LICENSE.optee_ftpm"
cp -f ms-tpm-20-ref/LICENSE "$out_dir/licenses/LICENSE.ms-tpm-20-ref"

ls -lh "$out_dir"
echo "::endgroup::"
