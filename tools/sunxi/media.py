# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot media placement (single source of truth for all offsets).

Mirrors the vendor setup.sh: boot0 and boot_package live at fixed sectors on
SD/eMMC/UFS, and at fixed offsets inside the SPI NOR.
"""

import re
import shlex
import struct
import zlib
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


@dataclass(frozen=True)
class Partition:
    name: str  # as shown to the user
    start: int  # bytes
    end: int  # bytes, exclusive


@dataclass(frozen=True)
class _GptLayout:
    partitions: list[Partition]
    entries_end: int  # first byte after the primary array's last block
    usable_end: int   # first byte after the last usable block


def _read_at(dev, offset, length):
    dev.seek(offset)
    return dev.read(length)


def _gpt_layout(dev):
    """Return the GPT layout or None. The header at LBA 1 identifies
    the logical block size, including 4 KiB UFS images."""
    for block in (512, 4096):
        head = _read_at(dev, block, block)
        if head[:8] != b"EFI PART":
            continue
        if len(head) < 92:
            raise MediaError("the GPT header is truncated")
        length, crc = struct.unpack_from("<II", head, 12)
        if not 92 <= length <= len(head) or zlib.crc32(
                head[:16] + bytes(4) + head[20:length]) != crc:
            raise MediaError("invalid GPT header size or CRC")
        current, backup, first_lba, last_lba = struct.unpack_from("<4Q", head, 24)
        entries, count, size, table_crc = struct.unpack_from("<QIII", head, 72)
        end_lba = entries + (count * size + block - 1) // block
        if (current != 1 or entries < 2 or not 128 <= size <= 4096 or
                size % 8 or not 1 <= count <= 4096 or
                not end_lba <= first_lba <= last_lba < backup):
            raise MediaError("the GPT header is damaged")
        table = _read_at(dev, entries * block, count * size)
        if len(table) < count * size:
            raise MediaError("the GPT partition array cannot be read")
        if zlib.crc32(table) != table_crc:
            raise MediaError("invalid GPT partition array CRC")
        parts = []
        for i in range(count):
            entry = table[i * size:(i + 1) * size]
            if not any(entry[:16]):
                continue
            first, last = struct.unpack_from("<QQ", entry, 32)
            if not first_lba <= first <= last <= last_lba:
                raise MediaError(f"invalid extent of GPT partition {i + 1}")
            label = entry[56:128].decode("utf-16-le", "replace").split("\0")[0]
            parts.append(Partition(f"{i + 1} ({label})" if label else f"{i + 1}",
                                   first * block, (last + 1) * block))
        # Match OpteeSuppDtCheckArea. A larger entry array can extend
        # into BOOT0 even if partition 1 starts well beyond the firmware.
        return _GptLayout(parts, end_lba * block, (last_lba + 1) * block)
    return None


def _mbr_partitions(dev, block):
    mbr = _read_at(dev, 0, 512)
    if len(mbr) < 512 or mbr[510:] != b"\x55\xaa":
        return []
    parts = []
    for i in range(4):
        entry = mbr[446 + 16 * i:462 + 16 * i]
        start, count = struct.unpack_from("<II", entry, 8)
        if entry[0] not in (0, 0x80):
            # a boot sector: a file system on the whole disk
            raise MediaError("the disk holds a file system without a "
                             "partition table")
        if entry[4] == 0xEE:
            raise MediaError("the disk is marked as GPT, but its GPT header "
                             "cannot be found")
        if entry[4] and count:
            parts.append(Partition(f"{i + 1}", start * block,
                                   (start + count) * block))
    return parts


def read_partitions(dev, block=SECTOR):
    """Partitions of the disk open as `dev` (binary file); [] without a
    partition table. `block` is the logical block size, for an MBR."""
    gpt = _gpt_layout(dev)
    return gpt.partitions if gpt else _mbr_partitions(dev, block)


def check_partitions(media, boot0, package, dev, block=SECTOR):
    """Refuse writes that would overwrite a partition or GPT metadata."""
    lay = MEDIA[media]
    if lay.mtd:
        return
    gpt = _gpt_layout(dev)
    parts = gpt.partitions if gpt else _mbr_partitions(dev, block)
    for what, start, data in (("boot0", lay.boot0_offset, boot0),
                              ("boot_package", lay.package_offset, package)):
        end = start + len(data)
        if gpt and (start < gpt.entries_end or end > gpt.usable_end):
            raise MediaError(f"{what} (0x{start:x}..0x{end:x}) would "
                             "overlap GPT metadata")
        for part in parts:
            if part.start < end and start < part.end:
                raise MediaError(
                    f"{what} (0x{start:x}..0x{end:x}) would overwrite "
                    f"partition {part.name} (0x{part.start:x}.."
                    f"0x{part.end:x}); start the first partition at 16 MiB "
                    "or later")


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
