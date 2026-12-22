# SPDX-License-Identifier: GPL-2.0-or-later
"""Host-side helpers for building Allwinner sunxi boot images."""

import sys


class SunxiError(Exception):
    """Raised for any user-facing failure (bad input, layout violation)."""


def run_command(func, args):
    """Run a CLI handler, turning SunxiError/OSError into a clean exit status."""
    try:
        return func(args) or 0
    except (SunxiError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
