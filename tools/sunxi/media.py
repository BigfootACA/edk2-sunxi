# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot media placement (single source of truth for all offsets).

Mirrors the vendor setup.sh: boot0 and boot_package live at fixed sectors on
SD/eMMC/UFS, and at fixed offsets inside the SPI NOR.
"""

import re
import shlex
from dataclasses import dataclass

from . import SunxiError, headers, toc1

SECTOR = 512
IMAGE_ALIGN = 1 << 20
SPINOR_DEFAULT_SIZE = 16 << 20
PACKAGE_FILE = "boot_package.fex"
# Same disk window as SunxiBootPackageFmpDeviceLib. At 12 MiB the
# package has 3.5 MiB before the A7Z OP-TEE raw area at 15.5 MiB.
DISK_PACKAGE_MAX_SIZE = 0x380000


@dataclass(frozen=True)
class Layout:
    boot0_file: str  # default file name of the matching boot0 binary
    boot0_sector: int
    package_sector: int
    mtd: bool = False  # SPI NOR: erase first, no fsync on the char device

    @property
    def boot0_offset(self):
        return self.boot0_sector * SECTOR

    @property
    def package_offset(self):
        return self.package_sector * SECTOR


MEDIA = {
    "sd": Layout("boot0_sdcard.bin", 256, 24576),
    "emmc": Layout("boot0_sdcard.bin", 256, 24576),
    "ufs": Layout("boot0_ufs.bin", 2064, 24576),
    "spinor": Layout("boot0_spinor.bin", 0, 512, mtd=True),
}


class MediaError(SunxiError):
    pass


def parse_size(text):
    """Parse '16M', '8m', '0x100000', '4096' into bytes."""
    m = re.fullmatch(r"(0x[0-9a-f]+|\d+)([kmg]?)", text.strip(), re.I)
    if not m:
        raise MediaError(f"invalid size {text!r}")
    return int(m[1], 0) << {"": 0, "k": 10, "m": 20, "g": 30}[m[2].lower()]


def check_inputs(media, boot0, package):
    """Validate boot0/package contents and their fit; returns the Layout."""
    lay = MEDIA[media]
    if not headers.BOOT0_HEAD.matches(boot0):
        raise MediaError("boot0 image lacks the eGON.BT0 magic")
    if not lay.mtd and len(package) > DISK_PACKAGE_MAX_SIZE:
        raise MediaError(
            f"{media}: boot_package is 0x{len(package):x} bytes, exceeds "
            f"the 0x{DISK_PACKAGE_MAX_SIZE:x}-byte disk window")
    problems = toc1.verify(package)
    if problems:
        raise MediaError("invalid boot_package: " + "; ".join(problems))
    if lay.boot0_offset + len(boot0) > lay.package_offset:
        raise MediaError(
            f"boot0 (0x{len(boot0):x} bytes at 0x{lay.boot0_offset:x}) "
            f"overlaps the package at 0x{lay.package_offset:x}")
    return lay


def build_image(media, boot0, package, size=None):
    """Return a raw image with boot0 and package at their media offsets.

    SD/eMMC/UFS images are as small as possible (package end rounded up to
    1 MiB); `size` only applies to spinor (default 16 MiB).
    """
    lay = check_inputs(media, boot0, package)
    end = lay.package_offset + len(package)
    if lay.mtd:
        size = size or SPINOR_DEFAULT_SIZE
        if end > size:
            raise MediaError(f"package ends at 0x{end:x}, beyond the "
                             f"0x{size:x}-byte SPI NOR image")
        img = bytearray(b"\xff" * size)  # erased NOR reads as 0xff
    else:
        img = bytearray(toc1.align(end, IMAGE_ALIGN))
    img[lay.boot0_offset:lay.boot0_offset + len(boot0)] = boot0
    img[lay.package_offset:end] = package
    return bytes(img)


def dd_commands(media, boot0_path, package_path, device="$DEV"):
    """Return (comment lines, dd commands) writing the files to `device`.

    `device` is inserted verbatim (default: the shell variable $DEV).
    """
    lay = MEDIA[media]
    conv = "notrunc" if lay.mtd else "notrunc,fsync"
    cmds = [f"dd if={shlex.quote(src)} of={device} bs={SECTOR} "
            f"seek={sector} conv={conv}"
            for src, sector in ((boot0_path, lay.boot0_sector),
                                (package_path, lay.package_sector))]
    notes = ["# SPI NOR must be erased first: flash_erase <mtd> 0 <blocks>"
             ] if lay.mtd else []
    return notes, cmds
