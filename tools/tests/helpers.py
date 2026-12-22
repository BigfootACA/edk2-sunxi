# SPDX-License-Identifier: GPL-2.0-or-later
"""Shared test helpers: import path setup, vendor sample lookup, CLI runner."""

import contextlib
import io
import os
import random
import sys
import unittest

TOOLS_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

from sunxi import headers, toc1  # noqa: E402

# Default: the vendor files tools/fetch_vendor.sh downloads for the Cubie A7Z.
VENDOR_DIR = os.environ.get(
    "SUNXI_VENDOR_DIR",
    os.path.join(os.path.dirname(TOOLS_DIR), "misc", "vendor", "radxa-cubie-a7z"))

requires_vendor = unittest.skipUnless(
    os.path.isfile(os.path.join(VENDOR_DIR, "boot_package.fex")),
    f"vendor sample files not found in {VENDOR_DIR} (set SUNXI_VENDOR_DIR)")


def vendor_path(name):
    return os.path.join(VENDOR_DIR, name)


def vendor_bytes(name):
    with open(vendor_path(name), "rb") as f:
        return f.read()


def run_cli(module, *argv):
    """Run module.main(argv); return (exit status, stdout, stderr)."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            status = module.main([str(a) for a in argv])
        except SystemExit as exc:  # argparse errors
            status = exc.code
    return status, out.getvalue(), err.getvalue()


def synthetic_package(sizes=(1000, 0x400, 5000), seed=1):
    """Return (package bytes, items) built from random blobs."""
    rng = random.Random(seed)
    items = [toc1.Toc1Item(name, rng.randbytes(size))
             for name, size in zip(("u-boot", "monitor", "scp"), sizes)]
    return toc1.build(toc1.Toc1Package(items=items)), items


def synthetic_boot0(size=0x3000, seed=2):
    """A blob that passes the boot0 sanity check (eGON.BT0 magic)."""
    body = random.Random(seed).randbytes(size - 12)
    return b"\0\0\0\0" + headers.BOOT0_MAGIC + body
