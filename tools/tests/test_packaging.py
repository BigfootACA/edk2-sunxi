# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the BL32 wrapper and recovery preflight without talking to hardware."""

import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from helpers import TOOLS_DIR
from fel.sunxi_fel_boot import optee_run_addr

WRAP = Path(TOOLS_DIR) / "mk_optee_item.sh"
RECOVER = Path(TOOLS_DIR) / "fel" / "a7z_recover.py"


class OpteeItemTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.raw = Path(tmp.name) / "tee-raw.bin"
        self.item = Path(tmp.name) / "optee.bin"

    def wrap(self, *extra):
        return subprocess.run([WRAP, self.raw, self.item, *extra],
                              capture_output=True, text=True)

    def test_round_trip(self):
        for length in (1, 511, 512, 513):
            with self.subTest(length=length):
                payload = bytes(i & 255 for i in range(length))
                self.raw.write_bytes(payload)
                result = self.wrap()
                self.assertEqual(result.returncode, 0, result.stderr)
                data = self.item.read_bytes()
                self.assertEqual(len(data), 4096 + ((length + 511) // 512) * 512)
                self.assertEqual(struct.unpack_from("<I", data)[0], 0x14000400)
                self.assertEqual(struct.unpack_from("<I", data, 20)[0], len(data))
                self.assertEqual(optee_run_addr(data), 0x48200000)
                self.assertEqual(data[4096:4096+length], payload)
                self.assertFalse(any(data[4096+length:]))

    def test_explicit_address(self):
        self.raw.write_bytes(b"data")
        for addr in ("0x48300000", str(0x48300000)):
            result = self.wrap(addr)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(optee_run_addr(self.item.read_bytes()), 0x48300000)

    def test_invalid_input_preserves_output(self):
        self.item.write_bytes(b"original")
        self.assertNotEqual(self.wrap().returncode, 0)
        self.raw.write_bytes(b"")
        self.assertNotEqual(self.wrap().returncode, 0)
        self.raw.write_bytes(b"data")
        for addr in ("bad", "0", "-1", "0x100000000", "0xfffff000", "0xffffef00"):
            with self.subTest(addr=addr):
                self.assertNotEqual(self.wrap(addr).returncode, 0)
                self.assertEqual(self.item.read_bytes(), b"original")

    def test_same_file(self):
        self.raw.write_bytes(b"data")
        self.item.symlink_to(self.raw)
        self.assertNotEqual(self.wrap().returncode, 0)
        self.assertEqual(self.raw.read_bytes(), b"data")


class RecoveryTests(unittest.TestCase):
    def test_missing_payload_rejected_before_connect(self):
        with tempfile.TemporaryDirectory() as empty:
            result = subprocess.run([
                sys.executable, "-I", RECOVER, "--board-dir", empty,
                "--fd", "missing.fd", "--optee", "missing.bin",
                "--console", "invalid.example", "1032", "--ssh", "invalid.example",
                "--fel-path", "1-1"], cwd=empty, capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("missing file: missing.fd", result.stderr)
