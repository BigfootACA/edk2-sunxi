#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Validate licenses, vendor/key hygiene, Markdown links, and CI ASCII rules."""
import pathlib
import re
import subprocess
import sys


def git_tracked_files(root: pathlib.Path, pattern: str) -> list[str]:
    try:
        out = subprocess.check_output(
            ["git", "-C", str(root), "ls-files", pattern],
            text=True,
            stderr=subprocess.DEVNULL,
        )
    except (subprocess.CalledProcessError, FileNotFoundError):
        return []
    return [line for line in out.strip().splitlines() if line]


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[2]
    errors: list[str] = []

    for req in ["LICENSE", "LICENSE.BSD-2-Clause-Patent", "THIRD_PARTY_LICENSES.md"]:
        if not (root / req).is_file():
            errors.append(f"Missing required license file: {req}")

    for pat in ["*.key", "*.pfx", "*.p12", "misc/vendor/*"]:
        tracked = git_tracked_files(root, pat)
        if tracked:
            errors.append(f"Forbidden tracked files matching {pat}: {tracked}")

    link_re = re.compile(r"\[[^\]]+\]\(([^)#]+)(?:#[^)]*)?\)")
    md_files: list[pathlib.Path] = []
    for rel in ["README.md", "README.zh.md", "tools/fel/README.md"]:
        p = root / rel
        if p.is_file():
            md_files.append(p)
        else:
            errors.append(f"Missing documentation file: {rel}")

    docs_dir = root / "docs"
    if docs_dir.is_dir():
        md_files.extend(sorted(docs_dir.rglob("*.md")))

    for md in md_files:
        text = md.read_text(encoding="utf-8")
        for target in link_re.findall(text):
            if target.startswith(("http://", "https://", "mailto:")):
                continue
            resolved = (md.parent / target).resolve()
            if not resolved.exists():
                rel_md = md.relative_to(root)
                errors.append(f"Broken link in {rel_md}: {target}")

    for folder in [".github/workflows", "tools/ci"]:
        d = root / folder
        if not d.exists():
            continue
        for p in sorted(d.rglob("*")):
            if not p.is_file() or "__pycache__" in p.parts:
                continue
            data = p.read_bytes()
            for idx, b in enumerate(data):
                if b >= 128:
                    line_no = data[:idx].count(b"\n") + 1
                    rel = p.relative_to(root)
                    errors.append(f"Non-ASCII byte 0x{b:02x} in {rel}:{line_no}")
                    break

    if errors:
        for e in errors:
            print(f"::error::{e}")
        return 1

    print(
        f"Docs ({len(md_files)} files), licenses, hygiene, and CI ASCII checks passed."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
