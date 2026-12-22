# SPDX-License-Identifier: GPL-2.0-or-later
import os
import struct
import subprocess
import sys
import tempfile
import unittest

import helpers
from helpers import TOOLS_DIR, requires_vendor, run_cli
from sunxi import headers, toc1
import sunxi_fd_post as fd_post

FD_SIZE = 0x240000


def make_dtb(size=0x1000):
    """A minimal blob with a valid FDT magic and totalsize."""
    blob = struct.pack(">II", 0xD00DFEED, size) + bytes(range(256)) * (
        size // 256 + 1)
    return blob[:size]


def make_fd(dtb=None, dtb_offset=0x200000, hole=0xFF):
    """Synthetic FD following the documented layout.

    Like GenFds output, unused space is padded with 0xff; the boot head is
    written explicitly (zeros except the defined fields).
    """
    fd = bytearray(b"\xff" * FD_SIZE)
    fd[:0x640] = bytes(0x640)
    fd[0x1FF000:0x200000] = bytes([hole]) * 0x1000
    struct.pack_into("<I", fd, 0, 0x14000400)
    fd[4:12] = headers.BOOT_MAGIC
    headers.BOOT_HEAD.set(fd, "run_addr", 0x4A000000)
    headers.BOOT_HEAD.set(fd, "dtb_offset", dtb_offset)
    fv = 0x1000
    fd[fv:fv + 0x100] = bytes(0x100)  # FV header
    fd[fv + 0x10:fv + 0x20] = b"\x11" * 16  # FileSystemGuid
    struct.pack_into("<Q", fd, fv + 0x20, 0x1FE000)  # FvLength
    fd[fv + 0x28:fv + 0x2C] = b"_FVH"
    fd[fv + 0x100:fv + 0x2000] = b"\xA5" * 0x1F00  # some FV payload
    if dtb is not None:
        fd[0x200000:0x200000 + len(dtb)] = dtb
    return fd


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def write(self, name, data):
        path = os.path.join(self.tmp.name, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def read(self, path):
        with open(path, "rb") as f:
            return f.read()


class CheckTests(Base):
    def problems(self, fd, **kw):
        return fd_post.check_fd(bytes(fd), **kw)[0]

    def test_valid_fd_passes(self):
        problems, info = fd_post.check_fd(bytes(make_fd(make_dtb())))
        self.assertEqual(problems, [])
        self.assertIn("run_addr = 0x4a000000", info)
        self.assertIn("dtb_offset = 0x200000", info)
        self.assertIn("dram_scan_size = 0 MB", info)
        self.assertIn("fd size 0x240000, DTB region 0x40000 bytes", info)

    def test_bad_jump(self):
        fd = make_fd(make_dtb())
        struct.pack_into("<I", fd, 0, 0x14000401)
        self.assertTrue(any("first word" in p for p in self.problems(fd)))

    def test_bad_magic(self):
        fd = make_fd(make_dtb())
        fd[4:9] = b"xxxxx"
        self.assertTrue(any("magic 'uboot'" in p for p in self.problems(fd)))

    def test_bad_dtb_offset(self):
        fd = make_fd(make_dtb(), dtb_offset=0x121C24)
        self.assertTrue(any("dtb_offset" in p for p in self.problems(fd)))

    def test_missing_fv(self):
        fd = make_fd(make_dtb())
        fd[0x1028:0x102C] = b"\0\0\0\0"
        self.assertTrue(any("_FVH" in p for p in self.problems(fd)))

    def test_fv_overruns_hole(self):
        fd = make_fd(make_dtb())
        struct.pack_into("<Q", fd, 0x1020, 0x1FF000)
        self.assertTrue(any("overruns" in p for p in self.problems(fd)))

    def test_hole_uniform_fill_accepted(self):
        for fill in (0x00, 0xFF):
            fd = make_fd(make_dtb(), hole=fill)
            self.assertEqual(self.problems(fd), [], hex(fill))

    def test_hole_with_data_rejected(self):
        for fill, stray in ((0xFF, 0x00), (0xFF, 0x01), (0x00, 0xFF),
                            (0x00, 0x01)):
            for off in (0x1FF000, 0x1FFFFF):
                fd = make_fd(make_dtb(), hole=fill)
                fd[off] = stray
                self.assertTrue(any("uniformly" in p
                                    for p in self.problems(fd)),
                                (hex(fill), hex(stray), hex(off)))
        # a uniform fill with some other byte is data too
        self.assertTrue(any("uniformly" in p for p in self.problems(
            make_fd(make_dtb(), hole=0xA5))))

    def test_dtb_checks(self):
        self.assertTrue(any("DTB magic" in p
                            for p in self.problems(make_fd())))
        self.assertEqual(self.problems(make_fd(), require_dtb=False), [])
        fd = make_fd(make_dtb())
        struct.pack_into(">I", fd, 0x200004, 0x50000)  # totalsize > region
        self.assertTrue(any("exceeds" in p for p in self.problems(fd)))

    def test_too_small(self):
        self.assertTrue(self.problems(b"\0" * 0x1000))

    def test_cli(self):
        good = self.write("good.fd", make_fd(make_dtb()))
        status, out, _ = run_cli(fd_post, "check", good)
        self.assertEqual(status, 0)
        self.assertTrue(out.endswith("OK\n"))
        bad = make_fd(make_dtb())
        bad[0x1FF800] = 1
        status, _, err = run_cli(fd_post, "check", self.write("bad.fd", bad))
        self.assertEqual(status, 1)
        self.assertIn("error: 0x1ff000..0x200000 is not uniformly 0x00 or "
                      "0xff", err)
        status, _, _ = run_cli(fd_post, "check", self.write("n.fd", make_fd()))
        self.assertEqual(status, 1)
        status, _, _ = run_cli(fd_post, "check", "--no-dtb",
                               self.write("n.fd", make_fd()))
        self.assertEqual(status, 0)
        status, _, err = run_cli(fd_post, "check",
                                 os.path.join(self.tmp.name, "missing"))
        self.assertEqual(status, 1)
        self.assertIn("error:", err)

    def test_script_runs_isolated(self):
        good = self.write("good.fd", make_fd(make_dtb()))
        proc = subprocess.run(
            [sys.executable, "-I", os.path.join(TOOLS_DIR, "sunxi_fd_post.py"),
             "check", good], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)


class PatchTests(Base):
    def test_patch_embeds_dtb(self):
        dtb = make_dtb(0x1234 // 4 * 4)
        stale = make_dtb(0x8000)
        fd_path = self.write("in.fd", make_fd(stale, dtb_offset=0x121C24))
        dtb_path = self.write("a.dtb", dtb)
        out = os.path.join(self.tmp.name, "out.fd")
        status, _, _ = run_cli(fd_post, "patch", fd_path, "--dtb", dtb_path,
                               "-o", out)
        self.assertEqual(status, 0)
        result = self.read(out)
        self.assertEqual(len(result), FD_SIZE)
        self.assertEqual(result[0x200000:0x200000 + len(dtb)], dtb)
        self.assertEqual(result[0x200000 + len(dtb):], b"\xff" * (
            FD_SIZE - 0x200000 - len(dtb)))  # stale DTB tail padded 0xff
        self.assertEqual(headers.BOOT_HEAD.get(result, "dtb_offset"), 0x200000)
        self.assertEqual(fd_post.check_fd(result)[0], [])
        orig = self.read(fd_path)
        self.assertEqual(result[:0x4F0], orig[:0x4F0])
        self.assertEqual(result[0x4F4:0x200000], orig[0x4F4:0x200000])
        # input untouched when -o is given
        self.assertEqual(headers.BOOT_HEAD.get(self.read(fd_path),
                                               "dtb_offset"), 0x121C24)

    def test_patch_in_place_idempotent(self):
        fd_path = self.write("in.fd", make_fd(dtb_offset=0))
        dtb_path = self.write("a.dtb", make_dtb())
        for _ in range(2):
            status, _, _ = run_cli(fd_post, "patch", fd_path, "--dtb",
                                   dtb_path)
            self.assertEqual(status, 0)
        self.assertEqual(fd_post.check_fd(self.read(fd_path))[0], [])
        self.assertFalse(os.path.exists(fd_path + ".tmp"))

    def test_patch_without_dtb_sets_offset_only(self):
        fd_path = self.write("in.fd", make_fd(dtb_offset=0))
        status, _, _ = run_cli(fd_post, "patch", fd_path)
        self.assertEqual(status, 0)
        self.assertEqual(headers.BOOT_HEAD.get(self.read(fd_path),
                                               "dtb_offset"), 0x200000)

    def test_dtb_too_big(self):
        fd_path = self.write("in.fd", make_fd())
        before = self.read(fd_path)
        for size in (0x40004, 0x50000):
            dtb_path = self.write("big.dtb", make_dtb(size))
            status, _, err = run_cli(fd_post, "patch", fd_path, "--dtb",
                                     dtb_path)
            self.assertEqual(status, 1)
            self.assertIn("exceeds the DTB region", err)
        self.assertEqual(self.read(fd_path), before)

    def test_dtb_exactly_fills_region(self):
        fd_path = self.write("in.fd", make_fd())
        dtb_path = self.write("max.dtb", make_dtb(0x40000))
        status, _, _ = run_cli(fd_post, "patch", fd_path, "--dtb", dtb_path)
        self.assertEqual(status, 0)

    def test_bad_dtb(self):
        fd_path = self.write("in.fd", make_fd())
        before = self.read(fd_path)
        for blob in (b"", b"not a dtb" * 10,
                     struct.pack(">II", 0xD00DFEED, 0x2000) + bytes(0x100)):
            status, _, err = run_cli(fd_post, "patch", fd_path, "--dtb",
                                     self.write("bad.dtb", blob))
            self.assertEqual(status, 1)
            self.assertIn("error:", err)
        self.assertEqual(self.read(fd_path), before)

    def test_patch_rejects_broken_fd(self):
        dtb_path = self.write("a.dtb", make_dtb())
        broken = make_fd()
        broken[0x1FF000] = 0x55  # data in the hole
        fd_path = self.write("hole.fd", broken)
        status, _, err = run_cli(fd_post, "patch", fd_path, "--dtb", dtb_path)
        self.assertEqual(status, 1)
        self.assertIn("uniformly 0x00 or 0xff", err)
        self.assertEqual(self.read(fd_path), bytes(broken))

        nohead = make_fd()
        nohead[4:12] = bytes(8)
        status, _, err = run_cli(fd_post, "patch",
                                 self.write("nohead.fd", nohead))
        self.assertEqual(status, 1)
        self.assertIn("magic 'uboot'", err)

        status, _, _ = run_cli(fd_post, "patch",
                               self.write("small.fd", bytes(0x1000)))
        self.assertEqual(status, 1)


@requires_vendor
class VendorDtbTests(Base):
    def test_patch_with_vendor_dtb(self):
        data = toc1.parse(helpers.vendor_bytes("boot_package.fex")) \
            .item("u-boot").data
        off = headers.BOOT_HEAD.get(data, "dtb_offset")
        size = struct.unpack_from(">I", data, off + 4)[0]
        dtb_path = self.write("vendor.dtb", data[off:off + size])
        fd_path = self.write("in.fd", make_fd())
        status, out, _ = run_cli(fd_post, "patch", fd_path, "--dtb", dtb_path)
        self.assertEqual(status, 0, out)
        self.assertEqual(fd_post.check_fd(self.read(fd_path))[0], [])


if __name__ == "__main__":
    unittest.main()
