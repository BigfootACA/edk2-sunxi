# SPDX-License-Identifier: GPL-2.0-or-later
"""Allwinner TOC1 ("sunxi-package", boot_package.fex) parser and builder.

All fields are little-endian.

    0x00   header (0x40 bytes): name[16] magic add_sum serial_num status
           items_nr valid_len version_main version_sub reserved[3] "MIE;"
    0x40   items_nr entries of 0x170 bytes: name[64] data_offset data_len
           encrypt type run_addr index reserved[69] "IIE;"
    ...    item data, each item starting on a 0x400 boundary
    end    zero padding up to valid_len (a multiple of 0x4000)

add_sum is the u32 word sum over valid_len bytes, computed with the add_sum
field itself set to STAMP.
"""

import struct
from dataclasses import dataclass, field

from . import SunxiError

PACKAGE_NAME = b"sunxi-package"
MAGIC = 0x89119800
STAMP = 0x5F0A6C39
HEAD_END = b"MIE;"
ITEM_END = b"IIE;"
ITEM_TYPE_BIN = 3
DATA_ALIGN = 0x400
PACKAGE_ALIGN = 0x4000
ADD_SUM_OFFSET = 0x14

HEADER = struct.Struct("<16s8I12s4s")
ITEM = struct.Struct("<64s6I276s4s")
HEADER_SIZE = HEADER.size  # 0x40
ITEM_SIZE = ITEM.size  # 0x170
HEADER_RESERVED = bytes(12)
ITEM_RESERVED = bytes(276)


class Toc1Error(SunxiError):
    """The buffer is not a usable TOC1 package."""


@dataclass
class Toc1Item:
    name: str
    data: bytes
    encrypt: int = 0
    type: int = ITEM_TYPE_BIN
    run_addr: int = 0
    index: int = 0
    reserved: bytes = ITEM_RESERVED
    offset: int = 0  # position in the parsed package; build() recomputes it


@dataclass
class Toc1Package:
    items: list[Toc1Item] = field(default_factory=list)
    serial_num: int = 0
    status: int = 0
    version_main: int = 0
    version_sub: int = 0
    reserved: bytes = HEADER_RESERVED
    add_sum: int = 0  # as stored in the parsed package; build() recomputes it
    valid_len: int = 0  # as stored in the parsed package; build() recomputes it

    def item(self, name):
        for it in self.items:
            if it.name == name:
                return it
        names = ", ".join(it.name for it in self.items)
        raise Toc1Error(f"no item named {name!r} (package has: {names})")


def align(value, boundary):
    return (value + boundary - 1) // boundary * boundary


def checksum(buf):
    """Return add_sum for a package image (padded to valid_len)."""
    data = bytearray(buf) + bytes(-len(buf) % 4)
    struct.pack_into("<I", data, ADD_SUM_OFFSET, STAMP)
    return sum(struct.unpack(f"<{len(data) // 4}I", data)) & 0xFFFFFFFF


def layout(pkg):
    """Return ([data offset per item], valid_len) for a package."""
    pos = align(HEADER_SIZE + ITEM_SIZE * len(pkg.items), DATA_ALIGN)
    offsets = []
    for it in pkg.items:
        offsets.append(pos)
        pos = align(pos + len(it.data), DATA_ALIGN)
    return offsets, align(pos, PACKAGE_ALIGN)


def build(pkg):
    """Serialise a package, recomputing offsets, valid_len and add_sum."""
    if not pkg.items:
        raise Toc1Error("package has no items")
    offsets, valid_len = layout(pkg)
    buf = bytearray(valid_len)
    HEADER.pack_into(buf, 0, PACKAGE_NAME, MAGIC, 0, pkg.serial_num, pkg.status,
                     len(pkg.items), valid_len, pkg.version_main,
                     pkg.version_sub, pkg.reserved, HEAD_END)
    for i, (it, offset) in enumerate(zip(pkg.items, offsets)):
        name = it.name.encode("ascii")
        if not name or len(name) > 63 or b"\0" in name:
            raise Toc1Error(f"invalid item name {it.name!r}")
        ITEM.pack_into(buf, HEADER_SIZE + i * ITEM_SIZE, name, offset,
                       len(it.data), it.encrypt, it.type, it.run_addr,
                       it.index, it.reserved, ITEM_END)
        buf[offset:offset + len(it.data)] = it.data
    struct.pack_into("<I", buf, ADD_SUM_OFFSET, checksum(buf))
    return bytes(buf)


def parse(buf):
    """Parse a package; raises Toc1Error if the structure is unusable."""
    if len(buf) < HEADER_SIZE:
        raise Toc1Error("file too small for a TOC1 header")
    (name, magic, add_sum, serial_num, status, items_nr, valid_len,
     version_main, version_sub, reserved, _end) = HEADER.unpack_from(buf)
    if name.rstrip(b"\0") != PACKAGE_NAME or magic != MAGIC:
        raise Toc1Error("not a sunxi-package (bad name or magic)")
    if HEADER_SIZE + items_nr * ITEM_SIZE > len(buf):
        raise Toc1Error(f"item table ({items_nr} entries) exceeds the file")
    if valid_len > len(buf):
        raise Toc1Error(f"truncated: valid_len 0x{valid_len:x} > file size "
                        f"0x{len(buf):x}")
    pkg = Toc1Package(serial_num=serial_num, status=status,
                      version_main=version_main, version_sub=version_sub,
                      reserved=reserved, add_sum=add_sum, valid_len=valid_len)
    for i in range(items_nr):
        (raw_name, offset, length, encrypt, type_, run_addr, index, item_res,
         _end) = ITEM.unpack_from(buf, HEADER_SIZE + i * ITEM_SIZE)
        if offset + length > len(buf):
            raise Toc1Error(f"item {i} data (0x{offset:x}+0x{length:x}) "
                            "exceeds the file")
        pkg.items.append(Toc1Item(
            raw_name.split(b"\0")[0].decode("ascii", "replace"),
            bytes(buf[offset:offset + length]), encrypt, type_, run_addr,
            index, item_res, offset))
    return pkg


def verify(buf):
    """Return a list of problems found in a package image (empty = good)."""
    try:
        pkg = parse(buf)
    except Toc1Error as exc:
        return [str(exc)]
    problems = []
    if HEADER.unpack_from(buf)[-1] != HEAD_END:
        problems.append("header end marker is not 'MIE;'")
    if pkg.valid_len % PACKAGE_ALIGN:
        problems.append(f"valid_len 0x{pkg.valid_len:x} is not "
                        f"0x{PACKAGE_ALIGN:x}-aligned")
    if len(buf) != pkg.valid_len:
        problems.append(f"file size 0x{len(buf):x} != valid_len "
                        f"0x{pkg.valid_len:x}")
    for i in range(len(pkg.items)):
        if ITEM.unpack_from(buf, HEADER_SIZE + i * ITEM_SIZE)[-1] != ITEM_END:
            problems.append(f"item {i} end marker is not 'IIE;'")
    prev_end = HEADER_SIZE + ITEM_SIZE * len(pkg.items)
    for it in sorted(pkg.items, key=lambda x: x.offset):
        if it.offset % DATA_ALIGN:
            problems.append(f"item {it.name!r} offset 0x{it.offset:x} is not "
                            f"0x{DATA_ALIGN:x}-aligned")
        if it.offset < prev_end:
            problems.append(f"item {it.name!r} at 0x{it.offset:x} overlaps "
                            "the header or the previous item")
        prev_end = max(prev_end, it.offset + len(it.data))
    if prev_end > pkg.valid_len:
        problems.append("item data extends past valid_len")
    actual = checksum(buf[:pkg.valid_len])
    if actual != pkg.add_sum:
        problems.append(f"add_sum 0x{pkg.add_sum:08x} != computed "
                        f"0x{actual:08x}")
    return problems
