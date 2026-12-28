#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run host Python unit tests and syntax-check repository shell/Python scripts.
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"

echo "::group::Host unit tests (tools/tests)"
python3 -I -m unittest discover -s tools/tests -v
echo "::endgroup::"

echo "::group::ACPI and board device tree tests"
python3 -I -m unittest discover -s Silicon/Common/Drivers/AcpiDtDxe/Tests -v
echo "::endgroup::"

echo "::group::Shell syntax checks"
for f in build.sh scripts/*.sh tools/*.sh tools/ci/*.sh; do
    [[ -f "$f" ]] || continue
    bash -n "$f"
    echo "bash -n OK: $f"
done
echo "::endgroup::"

echo "::group::Python syntax checks"
mapfile -t py_files < <(find tools -name '*.py' -not -path '*/__pycache__/*' | sort)
python3 -m py_compile "${py_files[@]}"
echo "py_compile OK (${#py_files[@]} files)"
echo "::endgroup::"
