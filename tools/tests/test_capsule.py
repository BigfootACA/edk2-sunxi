# SPDX-License-Identifier: GPL-2.0-or-later
"""Capsule preflight and preservation of previously generated files."""

import hashlib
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
    def test_board_guids(self):
        # Firmware classes must not be shared between board variants.
        self.assertEqual({
            name: capsule.board_fmp_guid(name) for name in (
                "radxa-cubie-a7z", "radxa-cm-a7", "radxa-cubie-a7a")
        }, {
            "radxa-cubie-a7z": "9e4dabb4-1d3f-476c-92e3-4b2564d54b34",
            "radxa-cm-a7": "5501bab8-66a5-4464-829c-21a4d28b6d06",
            "radxa-cubie-a7a": "f3369d4f-252a-454e-afa8-b82197f08395",
        })

    def test_version_matches_fd(self):
        with tempfile.TemporaryDirectory() as root, patch.object(capsule, "ROOT", root):
            out = Path(root) / "out" / "board"
            out.mkdir(parents=True)
            version = out / "fmp_version"
            fd = bytes(make_fd(make_dtb()))
            digest = hashlib.sha256(fd).hexdigest()
            version.write_text(f"0x1234 test-build\nfd-sha256={digest}\n")
            self.assertEqual(capsule.read_version_file("board", fd), 0x1234)
            for value in ("broken", "fd-sha256=", "fd-sha256=" + "0" * 64):
                version.write_text(f"0x1234 test-build\n{value}\n")
                with self.subTest(value=value), self.assertRaisesRegex(SunxiError, "does not match"):
                    capsule.read_version_file("board", fd)

    def test_legacy_version_uses_board_fd(self):
        with tempfile.TemporaryDirectory() as root, patch.object(capsule, "ROOT", root):
            conf = Path(root) / "configs" / "board.conf"
            conf.parent.mkdir()
            conf.write_text("PLATFORM_NAME=Platform\n")
            out = Path(root) / "out" / "board"
            out.mkdir(parents=True)
            (out / "fmp_version").write_text("0x12 build-id\n")
            with self.assertRaisesRegex(SunxiError, "--fw-version"):
                capsule.read_version_file("board", b"old")
            (out / "Platform_EFI.fd").write_bytes(b"new")
            with self.assertRaisesRegex(SunxiError, "does not match"):
                capsule.read_version_file("board", b"old")
            self.assertEqual(capsule.read_version_file("board", b"new"), 0x12)

    def test_skip_vendor_keeps_old_package_out_of_new_capsule(self):
        with tempfile.TemporaryDirectory() as root, patch.object(capsule, "ROOT", root):
            out = Path(root) / "out" / "board"
            out.mkdir(parents=True)
            old = package(make_fd(make_dtb()))
            (out / "boot_package.fex").write_bytes(old)
            dst = out / "boot_package.cap"
            dst.write_bytes(b"previous")
            new = make_fd(make_dtb(512))
            (out / "fmp_version").write_text(
                "0x15 new\nfd-sha256=" + hashlib.sha256(new).hexdigest() + "\n")
            argv = ("make", "-d", "board", "--guid", "9e4dabb4-1d3f-476c-92e3-4b2564d54b34")
            with patch.object(capsule, "generate_capsule") as sign:
                rc, _, err = helpers.run_cli(capsule, *argv)
                self.assertEqual(rc, 1)
                self.assertIn("does not match", err)
                sign.assert_not_called()
            self.assertEqual(dst.read_bytes(), b"previous")

            def generate(args, *opts):
                Path(opts[opts.index("-o") + 1]).write_bytes(b"new capsule")

            with patch.object(capsule.os.path, "samefile", return_value=False), \
                 patch.object(capsule, "generate_capsule", generate), \
                 patch.object(capsule, "verify_capsule") as verify:
                rc, _, err = helpers.run_cli(capsule, *argv, "--fw-version", "0x12", "--lsv", "2")
                self.assertEqual(rc, 0, err)
                self.assertEqual(verify.call_args.args[3:], (0x12, old, 2))
            self.assertEqual(dst.read_bytes(), b"new capsule")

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
