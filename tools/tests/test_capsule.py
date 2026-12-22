# SPDX-License-Identifier: GPL-2.0-or-later
"""Capsule preflight and preservation of previously generated files."""

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import helpers  # adds tools to the isolated import path
from sunxi import SunxiError, headers, toc1
import sunxi_capsule as capsule
from test_fd_post import make_dtb, make_fd


def package(fd, extra=()):
    items = [toc1.Toc1Item("u-boot", bytes(fd)),
             toc1.Toc1Item("monitor", bytes(4) + headers.MONITOR_MAGIC)]
    return toc1.build(toc1.Toc1Package(items=items + list(extra)))


class CapsuleTests(unittest.TestCase):
    def test_valid_package(self):
        capsule.check_package(package(make_fd(make_dtb())))

    def test_invalid_fd_inside_valid_toc1(self):
        for offset, data, message in (
                (0x2c, bytes(4), "run_addr"),
                (0x1028, bytes(4), "firmware volume"),
                (0x1020, bytes(8), "FV length"),
                (0x200000, bytes(4), "DTB magic"),
                (0x200004, struct.pack(">I", 8), "DTB totalsize")):
            with self.subTest(message=message):
                fd = make_fd(make_dtb())
                fd[offset:offset + len(data)] = data
                buf = package(fd)
                self.assertFalse(toc1.verify(buf))
                with self.assertRaisesRegex(SunxiError, message):
                    capsule.check_package(buf)

    def test_ambiguous_items(self):
        for name in ("monitor", "u-boot"):
            with self.subTest(name=name):
                buf = package(make_fd(make_dtb()), [toc1.Toc1Item(name, b"extra")])
                with self.assertRaisesRegex(SunxiError, "exactly one"):
                    capsule.check_package(buf)

    def test_item_count(self):
        extra = [toc1.Toc1Item(f"extra{i}", b"extra") for i in range(31)]
        fd = make_fd(make_dtb())
        capsule.check_package(package(fd, extra[:-1]))
        with self.assertRaisesRegex(SunxiError, "1..32"):
            capsule.check_package(package(fd, extra))

    def test_preserve_output_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / "boot.fex", Path(tmp) / "boot.cap"
            src.write_bytes(package(make_fd(make_dtb())))
            dst.write_bytes(b"previous")
            args = capsule.make_parser().parse_args([
                "make", "-d", "radxa-cubie-a7z", "--fw-version", "1",
                "--package", str(src), "-o", str(dst)])
            for failure in ("generate", "verify"):
                def generate(args, *opts):
                    Path(opts[opts.index("-o") + 1]).write_bytes(b"partial")
                    if failure == "generate":
                        raise subprocess.CalledProcessError(1, "GenerateCapsule")

                with self.subTest(failure=failure), \
                     patch.object(capsule.os.path, "samefile", return_value=False), \
                     patch.object(capsule, "generate_capsule", generate), \
                     patch.object(capsule, "verify_capsule", side_effect=SunxiError("verification failed")), \
                     self.assertRaisesRegex(SunxiError, "GenerateCapsule failed|verification failed"):
                    capsule.cmd_make(args)
                self.assertEqual(dst.read_bytes(), b"previous")
                self.assertEqual(set(Path(tmp).iterdir()), {src, dst})

    def test_same_package_and_capsule(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "input.fex"
            src.write_bytes(b"original")
            status, _, err = helpers.run_cli(capsule, "make", "-d", "radxa-cm-a7",
                                              "--package", str(src), "-o", str(src))
            self.assertNotEqual(status, 0)
            self.assertIn("output must differ", err)
            self.assertEqual(src.read_bytes(), b"original")
