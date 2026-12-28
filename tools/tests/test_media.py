# SPDX-License-Identifier: GPL-2.0-or-later
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

import helpers
from helpers import (TOOLS_DIR, requires_vendor, run_cli, synthetic_boot0,
                     synthetic_package)
from sunxi import media, toc1
import sunxi_media

FLASH_SH = os.path.join(TOOLS_DIR, "flash.sh")
MIB = 1 << 20
DISK_SIZE = 16 * MIB  # stand-in "device" for flash.sh; package lands at 12 MiB


class OffsetTests(unittest.TestCase):
    def test_vendor_offsets(self):
        sd = media.MEDIA["sd"]
        self.assertEqual((sd.boot0_offset, sd.package_offset),
                         (256 * 512, 24576 * 512))
        self.assertEqual(media.MEDIA["emmc"].boot0_offset, 256 * 512)
        self.assertEqual(media.MEDIA["emmc"].package_offset, 24576 * 512)
        ufs = media.MEDIA["ufs"]
        self.assertEqual((ufs.boot0_offset, ufs.package_offset),
                         (2064 * 512, 24576 * 512))
        nor = media.MEDIA["spinor"]
        self.assertEqual((nor.boot0_offset, nor.package_offset), (0, 0x40000))

    def test_boot0_names(self):
        self.assertEqual(media.MEDIA["sd"].boot0_file, "boot0_sdcard.bin")
        self.assertEqual(media.MEDIA["ufs"].boot0_file, "boot0_ufs.bin")
        self.assertEqual(media.MEDIA["spinor"].boot0_file, "boot0_spinor.bin")

    def test_parse_size(self):
        for text, want in (("16M", 16 * MIB), ("8m", 8 * MIB),
                           ("512K", 512 << 10), ("1G", 1 << 30),
                           ("4096", 4096), ("0x100000", MIB)):
            self.assertEqual(media.parse_size(text), want)
        for text in ("", "M", "1.5M", "-1", "16MB"):
            with self.assertRaises(media.MediaError):
                media.parse_size(text)


class ImageTests(unittest.TestCase):
    def setUp(self):
        self.boot0 = synthetic_boot0()
        self.package, _ = synthetic_package()

    def test_block_media_images(self):
        for name in ("sd", "emmc", "ufs"):
            lay = media.MEDIA[name]
            img = media.build_image(name, self.boot0, self.package)
            end = lay.package_offset + len(self.package)
            self.assertEqual(len(img), (end + MIB - 1) // MIB * MIB, name)
            self.assertEqual(
                img[lay.boot0_offset:lay.boot0_offset + len(self.boot0)],
                self.boot0)
            self.assertEqual(img[lay.package_offset:end], self.package)
            self.assertFalse(any(img[:lay.boot0_offset]), name)
            self.assertFalse(any(img[end:]), name)

    def test_spinor_image(self):
        img = media.build_image("spinor", self.boot0, self.package)
        self.assertEqual(len(img), 16 * MIB)
        self.assertEqual(img[:len(self.boot0)], self.boot0)
        self.assertEqual(img[0x40000:0x40000 + len(self.package)],
                         self.package)
        self.assertEqual(set(img[0x40000 + len(self.package):]), {0xFF})
        img = media.build_image("spinor", self.boot0, self.package, 8 * MIB)
        self.assertEqual(len(img), 8 * MIB)

    def test_disk_package_boundary(self):
        exact, _ = synthetic_package(sizes=(0x37f000, 256, 256))
        over, _ = synthetic_package(sizes=(0x380000, 256, 256))
        self.assertEqual(len(exact), 0x380000)
        self.assertEqual(len(over), len(exact) + toc1.PACKAGE_ALIGN)
        self.assertFalse(toc1.verify(over))
        for name in ("sd", "emmc", "ufs"):
            lay = media.check_inputs(name, self.boot0, exact)
            self.assertEqual(lay.package_offset + len(exact), 0xf80000)
            with self.assertRaisesRegex(media.MediaError, "disk window"):
                media.build_image(name, self.boot0, over)
        self.assertEqual(len(media.build_image("spinor", self.boot0, over)), 16 * MIB)

    def test_spinor_too_small(self):
        with self.assertRaises(media.MediaError):
            media.build_image("spinor", self.boot0, self.package, 0x40000)
        big, _ = synthetic_package(sizes=(2 * MIB, 10, 10))
        with self.assertRaises(media.MediaError):
            media.build_image("spinor", self.boot0, big, 2 * MIB)
        # but it fits in the default 16 MiB
        self.assertEqual(len(media.build_image("spinor", self.boot0, big)),
                         16 * MIB)

    def test_boot0_overlapping_package(self):
        huge = synthetic_boot0(0x40000 + 0x1000)
        with self.assertRaises(media.MediaError):
            media.build_image("spinor", huge, self.package)
        # the same boot0 is fine on SD (package is 12 MiB in)
        media.build_image("sd", huge, self.package)

    def test_input_validation(self):
        with self.assertRaises(media.MediaError):
            media.build_image("sd", self.package, self.package)  # no eGON
        with self.assertRaises(media.MediaError):
            media.build_image("sd", self.boot0, self.boot0)  # not a TOC1
        bad = bytearray(self.package)
        bad[0x900] ^= 1
        with self.assertRaises(media.MediaError):
            media.build_image("sd", self.boot0, bytes(bad))  # bad add_sum


class CliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.boot0 = os.path.join(self.tmp.name, "boot0.bin")
        self.package = os.path.join(self.tmp.name, "pkg.fex")
        with open(self.boot0, "wb") as f:
            f.write(synthetic_boot0())
        with open(self.package, "wb") as f:
            f.write(synthetic_package()[0])

    def test_build(self):
        out = os.path.join(self.tmp.name, "sd.img")
        status, _, _ = run_cli(sunxi_media, "build", "--media", "sd",
                               "--boot0", self.boot0, "--package",
                               self.package, "-o", out)
        self.assertEqual(status, 0)
        with open(out, "rb") as f, open(self.package, "rb") as p:
            img = f.read()
            self.assertEqual(img[24576 * 512:][:0x4000], p.read())

    def test_build_spinor_size(self):
        out = os.path.join(self.tmp.name, "nor.img")
        args = ("build", "--media", "spinor", "--boot0", self.boot0,
                "--package", self.package, "-o", out)
        self.assertEqual(run_cli(sunxi_media, *args)[0], 0)
        self.assertEqual(os.path.getsize(out), 16 * MIB)
        self.assertEqual(run_cli(sunxi_media, *args, "--spinor-size",
                                 "8M")[0], 0)
        self.assertEqual(os.path.getsize(out), 8 * MIB)
        status, _, err = run_cli(sunxi_media, *args, "--spinor-size", "256K")
        self.assertEqual(status, 1)
        self.assertIn("beyond", err)

    def test_build_help_warns_about_partition_table(self):
        status, out, _ = run_cli(sunxi_media, "build", "--help")
        self.assertEqual(status, 0)
        self.assertIn("partition table", out)

    def test_layout(self):
        expect = {
            "sd": ("boot0_sdcard.bin", 256, 24576),
            "emmc": ("boot0_sdcard.bin", 256, 24576),
            "ufs": ("boot0_ufs.bin", 2064, 24576),
            "spinor": ("boot0_spinor.bin", 0, 512),
        }
        for name, (boot0, b_sector, p_sector) in expect.items():
            status, out, _ = run_cli(sunxi_media, "layout", "--media", name)
            self.assertEqual(status, 0)
            lines = [l for l in out.splitlines() if l.startswith("dd ")]
            self.assertEqual(len(lines), 2)
            self.assertIn(f"if={boot0} of=$DEV bs=512 seek={b_sector} ",
                          lines[0])
            self.assertIn(f"if=boot_package.fex of=$DEV bs=512 "
                          f"seek={p_sector} ", lines[1])
            conv = "conv=notrunc" if name == "spinor" else \
                "conv=notrunc,fsync"
            self.assertTrue(all(l.endswith(conv) for l in lines), name)
            _, porcelain, _ = run_cli(sunxi_media, "layout", "--media", name,
                                      "--porcelain")
            self.assertEqual(porcelain.split(),
                             [boot0, str(b_sector), "boot_package.fex",
                              str(p_sector)])

    def test_layout_custom_paths_are_quoted(self):
        _, out, _ = run_cli(sunxi_media, "layout", "--media", "sd",
                            "--device", "/dev/sd x", "--boot0", "my boot0",
                            "--package", "p.fex")
        self.assertIn("if='my boot0' of='/dev/sd x' bs=512 seek=256", out)

    def test_check(self):
        args = ("check", "--media", "ufs", "--boot0", self.boot0,
                "--package")
        self.assertEqual(run_cli(sunxi_media, *args, self.package)[0], 0)
        status, _, err = run_cli(sunxi_media, *args, self.boot0)
        self.assertEqual(status, 1)
        self.assertIn("invalid boot_package", err)

    def test_script_runs_isolated(self):
        proc = subprocess.run(
            [sys.executable, "-I", os.path.join(TOOLS_DIR, "sunxi_media.py"),
             "layout", "--media", "sd"], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)


@unittest.skipUnless(shutil.which("bash") and shutil.which("dd"),
                     "bash/dd not available")
class FlashScriptTests(unittest.TestCase):
    """Run flash.sh against a regular file standing in for a block device."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.out = os.path.join(self.tmp.name, "out")
        os.mkdir(self.out)
        self.boot0 = synthetic_boot0()
        self.package, _ = synthetic_package()
        for name in ("boot0_sdcard.bin", "boot0_ufs.bin", "boot0_spinor.bin"):
            with open(os.path.join(self.out, name), "wb") as f:
                f.write(self.boot0)
        with open(os.path.join(self.out, "boot_package.fex"), "wb") as f:
            f.write(self.package)
        self.dev = os.path.join(self.tmp.name, "disk.img")
        self.canary = bytes(range(256)) * 2
        with open(self.dev, "wb") as f:
            f.truncate(DISK_SIZE)
            f.seek(0)
            f.write(self.canary)  # stands in for the partition table

    def flash(self, *args, **kw):
        return subprocess.run(["bash", FLASH_SH, *args], capture_output=True,
                              text=True, **kw)

    def test_writes_boot0_and_package_only(self):
        for name, boot0_sector in (("sd", 256), ("emmc", 256), ("ufs", 2064)):
            with open(self.dev, "r+b") as f:
                f.seek(0)
                f.write(self.canary)
                f.seek(256 * 512)
                f.write(bytes(DISK_SIZE - 256 * 512))
            proc = self.flash("-y", name, self.dev, self.out)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            with open(self.dev, "rb") as f:
                data = f.read()
            self.assertEqual(len(data), DISK_SIZE, "must not truncate")
            self.assertEqual(data[:512], self.canary)
            b0 = boot0_sector * 512
            self.assertEqual(data[b0:b0 + len(self.boot0)], self.boot0)
            p0 = 24576 * 512
            self.assertEqual(data[p0:p0 + len(self.package)], self.package)
            self.assertFalse(any(data[p0 + len(self.package):]))

    def test_abort_without_confirmation(self):
        with open(self.dev, "rb") as f:
            before = f.read()
        proc = self.flash("sd", self.dev, self.out, input="n\n")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("aborted", proc.stderr)
        with open(self.dev, "rb") as f:
            self.assertEqual(f.read(), before)

    def test_confirmation_accepts_yes(self):
        proc = self.flash("sd", self.dev, self.out, input="y\n")
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_refuses_bad_inputs(self):
        os.remove(os.path.join(self.out, "boot_package.fex"))
        proc = self.flash("-y", "sd", self.dev, self.out)
        self.assertEqual(proc.returncode, 1)
        self.assertIn("package not found", proc.stderr)

        with open(os.path.join(self.out, "boot_package.fex"), "wb") as f:
            f.write(b"junk")
        proc = self.flash("-y", "sd", self.dev, self.out)
        self.assertEqual(proc.returncode, 1)
        self.assertIn("invalid boot_package", proc.stderr)

        proc = self.flash("-y", "sd", self.dev + ".missing", self.out)
        self.assertEqual(proc.returncode, 1)
        self.assertNotEqual(proc.returncode, 0)

        self.assertEqual(self.flash("-y", "floppy", self.dev,
                                    self.out).returncode, 2)
        self.assertEqual(self.flash("-y", "sd").returncode, 2)

    def test_oversized_package_aborts_before_any_write(self):
        over, _ = synthetic_package(sizes=(0x380000, 256, 256))
        with open(os.path.join(self.out, "boot_package.fex"), "wb") as f:
            f.write(over)
        with open(self.dev, "r+b") as f:
            f.seek(0xf80000)
            f.write(b"reserved" * 65536)
            f.seek(0)
            before = f.read()
        proc = self.flash("-y", "ufs", self.dev, self.out)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("disk window", proc.stderr)
        with open(self.dev, "rb") as f:
            self.assertEqual(f.read(), before)

    def write_gpt(self, first, last, block=512, count=128, disk_size=128 * MIB):
        """Primary GPT for an image prefix. All LBAs use `block` bytes."""
        entry = (b"\x01" * 16 + b"\x02" * 16 + struct.pack("<QQQ", first, last, 0)
                 + "ESP".encode("utf-16-le").ljust(72, b"\0"))
        table = entry.ljust(count * 128, b"\0")
        blocks = (len(table) + block - 1) // block
        backup = disk_size // block - 1
        head = bytearray(struct.pack(
            "<8s4I4Q16sQ3I", b"EFI PART", 0x10000, 92, 0, 0, 1, backup,
            2 + blocks, backup - 1 - blocks, b"\x03" * 16, 2, count, 128,
            zlib.crc32(table)))
        struct.pack_into("<I", head, 16, zlib.crc32(head))
        with open(self.dev, "r+b") as f:
            f.seek(block)
            f.write(head)
            f.seek(2 * block)
            f.write(table)
            f.seek(0)
            return f.read()

    def test_gpt_array_at_boot0_boundary(self):
        for block in (512, 4096):
            # The largest entry array ending at the SD BOOT0 boundary
            # is allowed. One more entry consumes part of the next block.
            fits = (128 * 1024 - 2 * block) // 128
            for count in (fits, fits + 1):
                with self.subTest(block=block, count=count):
                    with open(self.dev, "wb") as f:
                        f.truncate(DISK_SIZE)
                    before = self.write_gpt(16 * MIB // block, 32 * MIB // block, block, count)
                    proc = self.flash("-y", "sd", self.dev, self.out)
                    if count == fits:
                        self.assertEqual(proc.returncode, 0, proc.stderr)
                    else:
                        self.assertIn("boot0", proc.stderr)
                        self.assertIn("overlap GPT metadata", proc.stderr)
                        self.assertNotEqual(proc.returncode, 0)
                        with open(self.dev, "rb") as f:
                            self.assertEqual(f.read(), before)

    def test_gpt_backup_overlaps_package(self):
        before = self.write_gpt(2048, 4095, disk_size=12 * MIB + 16384)
        proc = self.flash("-y", "sd", self.dev, self.out)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("boot_package", proc.stderr)
        self.assertIn("overlap GPT metadata", proc.stderr)
        with open(self.dev, "rb") as f:
            self.assertEqual(f.read(), before)

    def test_invalid_gpt_crc_preserves_disk(self):
        for offset, msg in ((512 + 16, "header"), (1024 + 56, "partition array")):
            with self.subTest(offset=offset):
                self.write_gpt(32768, 65535)
                with open(self.dev, "r+b") as f:
                    f.seek(offset)
                    value = f.read(1)[0]
                    f.seek(offset)
                    f.write(bytes([value ^ 1]))
                    f.seek(0)
                    before = f.read()
                proc = self.flash("-y", "ufs", self.dev, self.out)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(msg, proc.stderr)
                self.assertIn("CRC", proc.stderr)
                with open(self.dev, "rb") as f:
                    self.assertEqual(f.read(), before)

    def test_gpt_partition_extents(self):
        # Real header and table checksums, but inconsistent LBAs.
        for first, last in ((1, 15), (65536, 65535), (32768, 262143)):
            with self.subTest(first=first, last=last):
                self.write_gpt(first, last)
                with open(self.dev, "rb") as f, self.assertRaisesRegex(
                        media.MediaError, "invalid extent of GPT partition 1"):
                    media.read_partitions(f)

    def test_refuses_to_overwrite_a_partition(self):
        # The ESP of a normal installer: 1 MiB, right over the UFS boot0.
        for name, block in (("sd", 512), ("ufs", 512), ("ufs", 4096)):
            with open(self.dev, "r+b") as f:
                f.write(bytes(DISK_SIZE))
            before = self.write_gpt((1 << 20) // block, (14 << 20) // block - 1,
                                    block)
            proc = self.flash("-y", name, self.dev, self.out)
            self.assertEqual(proc.returncode, 1)
            self.assertIn("would overwrite partition 1 (ESP)", proc.stderr)
            with open(self.dev, "rb") as f:
                self.assertEqual(f.read(), before)
        proc = self.flash("-y", "-f", "ufs", self.dev, self.out)
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_accepts_partitions_behind_the_firmware(self):
        for block in (512, 4096):
            with open(self.dev, "r+b") as f:
                f.write(bytes(DISK_SIZE))
            self.write_gpt((16 << 20) // block, (64 << 20) // block, block)
            proc = self.flash("-y", "ufs", self.dev, self.out)
            self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_mbr_partitions(self):
        def mbr(kind, start, count, flag=0):
            return (bytes(446) + bytes([flag, 0, 0, 0, kind, 0, 0, 0])
                    + struct.pack("<II", start, count)).ljust(510, b"\0") \
                + b"\x55\xaa"
        for sector, message in (
                (mbr(0x0C, 2048, 65536), "would overwrite partition 1"),
                (mbr(0x0C, 32768, 65536), None),
                (mbr(0xEE, 1, 65536), "GPT header"),
                (mbr(0x20, 1, 1, flag=0x41), "without a partition table")):
            with open(self.dev, "r+b") as f:
                f.write(sector)
            proc = self.flash("-y", "sd", self.dev, self.out)
            if message is None:
                self.assertEqual(proc.returncode, 0, proc.stderr)
            else:
                self.assertEqual(proc.returncode, 1)
                self.assertIn(message, proc.stderr)

    def test_spinor_requires_mtd_device(self):
        proc = self.flash("-y", "spinor", self.dev, self.out)
        self.assertEqual(proc.returncode, 1)
        self.assertIn("not an MTD character device", proc.stderr)


@requires_vendor
class VendorMediaTests(unittest.TestCase):
    def test_vendor_images(self):
        boot0s = {"sd": "boot0_sdcard.bin", "emmc": "boot0_sdcard.bin",
                  "ufs": "boot0_ufs.bin", "spinor": "boot0_spinor.bin"}
        package = helpers.vendor_bytes("boot_package.fex")
        for name, boot0_name in boot0s.items():
            boot0 = helpers.vendor_bytes(boot0_name)
            lay = media.MEDIA[name]
            img = media.build_image(name, boot0, package)
            self.assertEqual(
                img[lay.boot0_offset:lay.boot0_offset + len(boot0)], boot0)
            self.assertEqual(
                img[lay.package_offset:lay.package_offset + len(package)],
                package)
            if name != "spinor":
                self.assertEqual(len(img),
                                 toc1.align(lay.package_offset + len(package),
                                            MIB))

    def test_vendor_spinor_package_fits_default_size(self):
        img = media.build_image("spinor", helpers.vendor_bytes(
            "boot0_spinor.bin"), helpers.vendor_bytes("boot_package.fex"))
        self.assertEqual(len(img), 16 * MIB)


if __name__ == "__main__":
    unittest.main()
