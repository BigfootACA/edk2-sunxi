#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify DCO Signed-off-by trailers and 80-char line wrapping on PR commits."""
import os
import re
import subprocess
import sys


def main() -> int:
    base = os.environ["BASE_SHA"]
    head = os.environ["HEAD_SHA"]
    commits = subprocess.check_output(
        ["git", "rev-list", f"{base}..{head}"], text=True
    ).splitlines()
    if not commits:
        print("No commits to check.")
        return 0

    errors: list[str] = []
    sob_re = re.compile(r"^Signed-off-by: .+ <.+@.+>$", re.MULTILINE)
    trailer_re = re.compile(r"^[A-Za-z-]+: ")

    for sha in commits:
        msg = subprocess.check_output(
            ["git", "log", "-1", "--format=%B", sha], text=True
        )
        if not sob_re.search(msg):
            errors.append(f"{sha[:12]}: missing 'Signed-off-by: Name <email>' trailer")
        for idx, line in enumerate(msg.splitlines(), 1):
            if len(line) > 80 and not trailer_re.match(line):
                errors.append(
                    f"{sha[:12]}:{idx}: line exceeds 80 chars ({len(line)}): {line}"
                )

    if errors:
        for e in errors:
            print(f"::error::{e}")
        return 1

    print(f"Verified {len(commits)} commit(s): Signed-off-by and <=80-char wrapping OK.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
