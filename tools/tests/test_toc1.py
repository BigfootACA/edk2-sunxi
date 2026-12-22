# SPDX-License-Identifier: GPL-2.0-or-later
import os
import struct
import subprocess
import sys
import tempfile
import unittest

import helpers
from helpers import TOOLS_DIR, requires_vendor, run_cli, synthetic_package
from sunxi import headers, toc1
import sunxi_package


def stamped_sum(buf):
    """Independent add_sum implementation: STAMP in place, sum all words."""
    words = list(struct.unpack(f"<{len(buf) // 4}I", buf))
    words[5] = toc1.STAMP
    return sum(words) & 0xFFFFFFFF


class Toc1SyntheticTests(unittest.TestCase):
    def test_struct_sizes(self):
        self.assertEqual(toc1.HEADER_SIZE, 0x40)
        self.assertEqual(toc1.ITEM_SIZE, 0x170)

    def test_build_parse(self):
        buf, items = synthetic_package()
        pkg = toc1.parse(buf)
        self.assertEqual([i.name for i in pkg.items],
                         ["u-boot", "monitor", "scp"])
        for got, want in zip(pkg.items, items):
            self.assertEqual(got.data, want.data)
            self.assertEqual(got.offset % 0x400, 0)
            self.assertEqual(got.type, 3)
        self.assertEqual([i.offset for i in pkg.items], [0x800, 0xC00, 0x1000])
        self.assertEqual(pkg.valid_len, 0x4000)
        self.assertEqual(len(buf), pkg.valid_len)
        self.assertEqual(pkg.add_sum, stamped_sum(buf))
        self.assertEqual(toc1.verify(buf), [])
        self.assertEqual(toc1.build(pkg), buf)

    def test_markers_and_name(self):
        buf, _ = synthetic_package()
        self.assertEqual(buf[:16], b"sunxi-package\0\0\0")
        self.assertEqual(struct.unpack_from("<I", buf, 0x10)[0], 0x89119800)
        self.assertEqual(buf[0x3C:0x40], b"MIE;")
        for i in range(3):
            self.assertEqual(buf[0x40 + i * 0x170 + 0x16C:][:4], b"IIE;")

    def test_valid_len_grows_in_0x4000_steps(self):
        buf, _ = synthetic_package(sizes=(0x4000, 10, 10))
        self.assertEqual(len(buf), 0x8000)
        self.assertEqual(toc1.parse(buf).items[1].offset, 0x4800)

    def test_reserved_bytes_preserved(self):
        buf, _ = synthetic_package()
        pkg = toc1.parse(buf)
        pkg.reserved = bytes(range(12))
        pkg.items[1].reserved = bytes(range(256)) + bytes(20)
        again = toc1.parse(toc1.build(pkg))
        self.assertEqual(again.reserved, pkg.reserved)
        self.assertEqual(again.items[1].reserved, pkg.items[1].reserved)

    def test_corruption_detected(self):
        buf, _ = synthetic_package()
        bad = bytearray(buf)
        bad[0x900] ^= 0xFF
        self.assertTrue(any("add_sum" in p for p in toc1.verify(bad)))

        bad = bytearray(buf)
        struct.pack_into("<I", bad, 0x40 + 0x40, 0x801)  # item 0 offset
        problems = " ".join(toc1.verify(bad))
        self.assertIn("aligned", problems)

        bad = bytearray(buf)
        bad[0x3C] = 0
        self.assertTrue(any("MIE;" in p for p in toc1.verify(bad)))

        bad = bytearray(buf)
        bad[0x40 + 0x170 + 0x16C] = 0
        self.assertTrue(any("item 1" in p for p in toc1.verify(bad)))

        self.assertTrue(any("file size" in p
                            for p in toc1.verify(buf + bytes(4))))

    def test_unparseable(self):
        buf, _ = synthetic_package()
        for bad in (b"", buf[:0x100], b"x" * 0x100,
                    buf[:0x2000]):  # truncated below valid_len
            with self.assertRaises(toc1.Toc1Error):
                toc1.parse(bad)
            self.assertTrue(toc1.verify(bad))

    def test_overlap_detected(self):
        buf = bytearray(synthetic_package()[0])
        struct.pack_into("<I", buf, 0x40 + 0x170 + 0x40, 0x800)  # monitor
        self.assertTrue(any("overlaps" in p for p in toc1.verify(buf)))

    def test_invalid_names_and_empty(self):
        with self.assertRaises(toc1.Toc1Error):
            toc1.build(toc1.Toc1Package())
        for name in ("", "x" * 64, "a\0b"):
            with self.assertRaises(toc1.Toc1Error):
                toc1.build(toc1.Toc1Package(
                    items=[toc1.Toc1Item(name, b"data")]))

    def test_item_lookup(self):
        pkg = toc1.parse(synthetic_package()[0])
        self.assertEqual(pkg.item("scp").name, "scp")
        with self.assertRaises(toc1.Toc1Error):
            pkg.item("nope")


class PackageCliSyntheticTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = self.tmp.name
        self.pkg_path = os.path.join(self.dir, "pkg.fex")
        self.buf, self.items = synthetic_package()
        with open(self.pkg_path, "wb") as f:
            f.write(self.buf)

    def path(self, *parts):
        return os.path.join(self.dir, *parts)

    def test_unpack_pack_roundtrip(self):
        status, _, _ = run_cli(sunxi_package, "unpack", self.pkg_path,
                               self.path("u"))
        self.assertEqual(status, 0)
        with open(self.path("u", "package.cfg")) as f:
            self.assertEqual(f.read(), "[package]\nitem=u-boot, u-boot.bin\n"
                             "item=monitor, monitor.bin\nitem=scp, scp.bin\n")
        status, _, _ = run_cli(sunxi_package, "pack", self.path("u",
                               "package.cfg"), "-o", self.path("re.fex"))
        self.assertEqual(status, 0)
        with open(self.path("re.fex"), "rb") as f:
            self.assertEqual(f.read(), self.buf)

    def test_cfg_attributes_roundtrip(self):
        pkg = toc1.parse(self.buf)
        pkg.version_main, pkg.serial_num = 2, 7
        pkg.items[2].run_addr, pkg.items[2].type = 0x48000000, 5
        buf = toc1.build(pkg)
        with open(self.path("attr.fex"), "wb") as f:
            f.write(buf)
        run_cli(sunxi_package, "unpack", self.path("attr.fex"), self.path("a"))
        run_cli(sunxi_package, "pack", self.path("a", "package.cfg"),
                "-o", self.path("attr2.fex"))
        with open(self.path("attr2.fex"), "rb") as f:
            self.assertEqual(f.read(), buf)

    def test_cfg_errors(self):
        for text in ("[package]\nitem=a\n", "[other]\n",
                     "[package]\nbogus=1\n", "item=a, b\n",
                     "[package]\nitem=a, nofile.bin\n",
                     "[package]\nitem=a, a.bin, wat=1\n"):
            with open(self.path("bad.cfg"), "w") as f:
                f.write(text)
            with open(self.path("a.bin"), "wb") as f:
                f.write(b"x")
            status, _, err = run_cli(sunxi_package, "pack",
                                     self.path("bad.cfg"), "-o",
                                     self.path("o.fex"))
            self.assertEqual(status, 1, text)
            self.assertIn("error:", err)

    def test_swap(self):
        new = b"N" * 3000
        with open(self.path("new.bin"), "wb") as f:
            f.write(new)
        status, _, _ = run_cli(sunxi_package, "swap", self.pkg_path,
                               "--item", "monitor", "--file",
                               self.path("new.bin"), "-o", self.path("r.fex"))
        self.assertEqual(status, 0)
        with open(self.path("r.fex"), "rb") as f:
            out = f.read()
        self.assertEqual(toc1.verify(out), [])
        pkg = toc1.parse(out)
        self.assertEqual(pkg.item("monitor").data, new)
        self.assertEqual(pkg.item("u-boot").data, self.items[0].data)
        self.assertEqual(pkg.item("scp").data, self.items[2].data)
        status, _, err = run_cli(sunxi_package, "swap", self.pkg_path,
                                 "--item", "nope", "--file",
                                 self.path("new.bin"), "-o", self.path("x"))
        self.assertEqual(status, 1)
        self.assertIn("no item named", err)

    def test_verify_and_info(self):
        status, out, _ = run_cli(sunxi_package, "verify", self.pkg_path)
        self.assertEqual((status, out.endswith("OK\n")), (0, True))
        status, out, _ = run_cli(sunxi_package, "info", self.pkg_path)
        self.assertEqual(status, 0)
        self.assertIn("u-boot", out)
        bad = bytearray(self.buf)
        bad[0x900] ^= 1
        with open(self.path("bad.fex"), "wb") as f:
            f.write(bad)
        status, _, err = run_cli(sunxi_package, "verify", self.path("bad.fex"))
        self.assertEqual(status, 1)
        self.assertIn("add_sum", err)
        status, _, _ = run_cli(sunxi_package, "info", self.path("bad.fex"))
        self.assertEqual(status, 1)

    def test_script_runs_isolated(self):
        """The script must find the sunxi package even under `python -I`."""
        proc = subprocess.run(
            [sys.executable, "-I", os.path.join(TOOLS_DIR, "sunxi_package.py"),
             "verify", self.pkg_path], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)


@requires_vendor
class Toc1VendorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw = helpers.vendor_bytes("boot_package.fex")
        cls.pkg = toc1.parse(cls.raw)

    def test_header_and_items(self):
        self.assertEqual(self.pkg.add_sum, 0x5D02041B)
        self.assertEqual(self.pkg.valid_len, 0x160000)
        self.assertEqual(len(self.raw), 0x160000)
        got = [(i.name, i.offset, len(i.data), i.encrypt, i.type, i.run_addr)
               for i in self.pkg.items]
        self.assertEqual(got, [("u-boot", 0x800, 0x12BA94, 0, 3, 0),
                               ("monitor", 0x12C400, 0x133D9, 0, 3, 0),
                               ("scp", 0x13F800, 0x1CAE8, 0, 3, 0)])

    def test_verify_clean(self):
        self.assertEqual(toc1.verify(self.raw), [])
        self.assertEqual(toc1.checksum(self.raw), self.pkg.add_sum)

    def test_build_reproduces_sample(self):
        self.assertEqual(toc1.build(self.pkg), self.raw)

    def test_cli_unpack_pack_identical(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "out")
            status, _, _ = run_cli(sunxi_package, "unpack",
                                   helpers.vendor_path("boot_package.fex"),
                                   out)
            self.assertEqual(status, 0)
            self.assertEqual(sorted(os.listdir(out)),
                             ["monitor.bin", "package.cfg", "scp.bin",
                              "u-boot.bin"])
            status, _, _ = run_cli(sunxi_package, "pack",
                                   os.path.join(out, "package.cfg"), "-o",
                                   os.path.join(tmp, "re.fex"))
            self.assertEqual(status, 0)
            with open(os.path.join(tmp, "re.fex"), "rb") as f:
                self.assertEqual(f.read(), self.raw)

    def test_uboot_head(self):
        data = self.pkg.item("u-boot").data
        head = headers.BOOT_HEAD.read(data)
        self.assertEqual(head["magic"], b"uboot\0\0\0")
        self.assertEqual(head["run_addr"], 0x4A000000)
        self.assertEqual(head["check_sum"], toc1.STAMP)
        self.assertEqual(head["align_size"], 0x4000)
        self.assertEqual(head["version"].rstrip(b"\0"), b"4.0.0")
        self.assertEqual(head["dtb_offset"], 0x121C24)
        dtb = head["dtb_offset"]
        self.assertEqual(struct.unpack_from(">I", data, dtb)[0], 0xD00DFEED)

    def test_monitor_head(self):
        data = self.pkg.item("monitor").data
        self.assertTrue(headers.MONITOR_HEAD.matches(data))
        head = headers.MONITOR_HEAD.read(data)
        self.assertEqual(head["magic"], b"monitor\0")
        self.assertEqual(head["version"].rstrip(b"\0"), b"CHKv1.0")
        self.assertFalse(headers.BOOT_HEAD.matches(data))

    def test_boot0_heads(self):
        for name in ("boot0_sdcard.bin", "boot0_ufs.bin", "boot0_spinor.bin"):
            data = helpers.vendor_bytes(name)
            head = headers.BOOT0_HEAD.read(data)
            self.assertEqual(head["length"], len(data), name)


if __name__ == "__main__":
    unittest.main()
