#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Archive staged board firmware outputs (all targets) as .7z and publish dev release.
set -euo pipefail

staging="${1:-staging}"
notes_file="release-notes.md"
assets=()
board_rows=()

if [[ ! -d "$staging" || -z "$(ls -A "$staging" 2>/dev/null)" ]]; then
    echo "::error::No built firmware artifacts found in $staging"
    exit 1
fi

if ! command -v 7z >/dev/null 2>&1; then
    sudo apt-get update
    sudo apt-get install -y --no-install-recommends p7zip-full
fi

date_prefix="$(date -u +%y.%m.%d)"
if [[ -n "${RELEASE_VERSION:-}" ]]; then
    ver="$RELEASE_VERSION"
else
    max_seq=0
    while IFS= read -r name; do
        if [[ "$name" =~ -${date_prefix//./\\.}\.([0-9]{2})\.7z$ ]]; then
            seq=$((10#${BASH_REMATCH[1]}))
            if (( seq > max_seq )); then
                max_seq=$seq
            fi
        fi
    done < <(gh release view dev --json assets -q '.assets[].name' 2>/dev/null || true)
    ver="${date_prefix}.$(printf '%02d' $((max_seq + 1)))"
fi

for dir in "$staging"/radxa-*; do
    [[ -d "$dir" ]] || continue
    board=$(basename "$dir")

    cp -f LICENSE LICENSE.BSD-2-Clause-Patent THIRD_PARTY_LICENSES.md "$dir/"
    mkdir -p "$dir/licenses"
    for target_dir in "$dir"/RELEASE "$dir"/DEBUG; do
        [[ -d "$target_dir" ]] || continue
        if [[ -d "$target_dir/licenses" ]]; then
            cp -rf "$target_dir/licenses/." "$dir/licenses/"
            rm -rf "$target_dir/licenses"
        fi
        comp_dir="$target_dir/components"
        mkdir -p "$comp_dir"
        for item in \
            boot0_*.bin \
            boot_package.fex \
            *_EFI.fd \
            optee.bin \
            AcpiDtDxe.efi \
            fmp_version \
            sunxi_media.py \
            sunxi; do
            for path in "$target_dir"/$item; do
                [[ -e "$path" ]] || continue
                mv "$path" "$comp_dir/"
            done
        done
    done

    archive_name="edk2-${board}-${ver}.7z"
    sha_name="${archive_name}.sha256"

    rm -f "$archive_name" "$sha_name"
    ( cd "$dir" && 7z a -t7z -mx=9 "$OLDPWD/$archive_name" . )
    sha256sum "$archive_name" > "$sha_name"
    assets+=("$archive_name" "$sha_name")

    contents=()
    [[ -d "$dir/RELEASE" ]] && contents+=("RELEASE")
    [[ -d "$dir/DEBUG" ]] && contents+=("DEBUG")
    joined=$(IFS=", "; echo "${contents[*]}")
    sz=$(du -h "$archive_name" | awk '{print $1}')
    hash=$(awk '{print $1}' "$sha_name")
    board_rows+=("| \`${archive_name}\` | \`${joined}\` | ${sz} | \`${hash}\` |")
done

if [[ "${#assets[@]}" -eq 0 ]]; then
    echo "::error::No release archives produced from $staging"
    exit 1
fi

server_url="${GITHUB_SERVER_URL:-https://github.com}"
repo="${GITHUB_REPOSITORY:-BigfootACA/edk2-sunxi}"
blob_base="${server_url%/}/${repo}/blob/${GITHUB_SHA}"
timestamp="$(date -u +%FT%TZ)"

{
    echo "Automated rolling dev firmware build (\`${ver}\`) of \`${GITHUB_SHA}\` (\`${timestamp}\`)."
    echo ""
    echo "> [!WARNING]"
    echo "> Development firmware under active bring-up. Verify your exact board and DRAM"
    echo "> variant before flashing, and keep USB FEL recovery available."
    echo "> See the [Firmware Installation Guide](${blob_base}/docs/en/install.md) ([ZH](${blob_base}/docs/zh/install.md))."
    echo ""
    echo "### Archives"
    echo ""
    echo "Each board \`.7z\` archive contains complete \`RELEASE/\` and \`DEBUG/\` builds with"
    echo "OP-TEE BL32 (StMM + fTPM) embedded in \`boot_package.fex\` and all \`dd\`-flashable"
    echo "media images (\`sd.img\`, \`emmc.img\`, \`ufs.img\`, \`spinor.img\`), plus \`flash.sh\`, \`fel/\`,"
    echo "and license notices (\`LICENSE\`, \`LICENSE.BSD-2-Clause-Patent\`, \`THIRD_PARTY_LICENSES.md\`, \`licenses/\`)."
    echo ""
    echo "| Archive | Included Targets | Size | SHA-256 |"
    echo "| --- | --- | --- | --- |"
    for row in "${board_rows[@]}"; do
        echo "$row"
    done
} > "$notes_file"

ls -lh "${assets[@]}"

git config user.name "github-actions[bot]"
git config user.email "github-actions[bot]@users.noreply.github.com"
git tag -f dev "$GITHUB_SHA"
git push -f origin dev

gh release delete dev --yes --cleanup-tag=false || true
gh release create dev "${assets[@]}" \
    --prerelease \
    --title "dev - ${ver} (${GITHUB_SHA::7})" \
    --notes-file "$notes_file"
