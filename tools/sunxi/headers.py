# SPDX-License-Identifier: GPL-2.0-or-later
"""Field tables for the Allwinner heads found at the start of boot images.

    spare_boot_head_t   u-boot / BL33 item (0x640 bytes), also the first
                        0x640 bytes of our edk2 FD
    spare_monitor_head  monitor / BL31 item
    boot0 head          boot0_*.bin (eGON.BT0)

Only fields whose layout is known are listed; the dram_para blob and the
uart/twi gpio tables are left alone (and preserved by patch operations).
All values are little-endian; "s" fields are fixed-size byte strings.
"""

import struct

from . import SunxiError

BOOT_HEAD_SIZE = 0x640
BOOT_MAGIC = b"uboot\0\0\0"
MONITOR_MAGIC = b"monitor\0"
BOOT0_MAGIC = b"eGON.BT0"

STORAGE_TYPES = {0: "NAND", 1: "SD", 2: "EMMC", 3: "NOR", 4: "EMMC3",
                 5: "SPI_NAND", 6: "SD1", 7: "EMMC0", 8: "UFS"}
WORK_MODES = {0: "boot", 0x10: "USB product"}


class HeadError(SunxiError):
    pass


class Head:
    """A fixed-layout struct whose 8-byte magic sits at offset 4."""

    def __init__(self, name, magic, fields):
        self.name = name
        self.magic = magic
        self.fields = {k: (off, struct.Struct("<" + fmt))
                       for k, (off, fmt) in fields.items()}

    def matches(self, buf, base=0):
        return buf[base + 4:base + 12] == self.magic

    def get(self, buf, field, base=0):
        off, st = self.fields[field]
        return st.unpack_from(buf, base + off)[0]

    def set(self, buf, field, value, base=0):
        """Patch one field in a bytearray (str values for "s" fields)."""
        off, st = self.fields[field]
        if isinstance(value, str):
            value = value.encode("ascii")
        st.pack_into(buf, base + off, value)

    def read(self, buf, base=0):
        """Return {field: value} for every known field."""
        if not self.matches(buf, base):
            raise HeadError(f"not a {self.name} (magic {self.magic!r} "
                            "missing at offset 4)")
        return {k: self.get(buf, k, base) for k in self.fields}


BOOT_HEAD = Head("spare_boot_head", BOOT_MAGIC, {
    "jump": (0x00, "I"),
    "magic": (0x04, "8s"),
    "check_sum": (0x0C, "I"),
    "align_size": (0x10, "I"),
    "length": (0x14, "I"),
    "uboot_length": (0x18, "I"),
    "version": (0x1C, "8s"),
    "platform": (0x24, "8s"),
    "run_addr": (0x2C, "I"),
    "run_clock": (0xB0, "I"),
    "run_core_vol": (0xB4, "I"),
    "uart_port": (0xB8, "I"),
    "twi_port": (0xCC, "I"),
    "work_mode": (0xE0, "I"),
    "storage_type": (0xE4, "I"),
    "secureos_exist": (0x4E8, "B"),
    "monitor_exist": (0x4E9, "B"),
    "func_mask": (0x4EA, "B"),
    "uboot_backup": (0x4EB, "B"),
    "uboot_start_sector_in_mmc": (0x4EC, "I"),
    "dtb_offset": (0x4F0, "i"),
    "boot_package_size": (0x4F4, "I"),
    "dram_scan_size": (0x4F8, "I"),  # MB
})

MONITOR_HEAD = Head("spare_monitor_head", MONITOR_MAGIC, {
    "jump": (0x00, "I"),
    "magic": (0x04, "8s"),
    "scp_base": (0x0C, "I"),
    "nboot_base": (0x10, "I"),
    "nos_base": (0x14, "I"),
    "secureos_base": (0x18, "I"),
    "version": (0x1C, "8s"),
    "platform": (0x24, "8s"),
    "reserved": (0x2C, "I"),  # 0x48000000 in the vendor image
})

BOOT0_HEAD = Head("boot0 head", BOOT0_MAGIC, {
    "jump": (0x00, "I"),
    "magic": (0x04, "8s"),
    "check_sum": (0x0C, "I"),
    "length": (0x10, "I"),
})


def format_value(name, value):
    """Human-readable rendering of one field value."""
    if isinstance(value, bytes):
        return value.rstrip(b"\0").decode("ascii", "replace")
    if name == "storage_type":
        return f"{value} ({STORAGE_TYPES.get(value, 'unknown')})"
    if name == "work_mode":
        return f"0x{value:x} ({WORK_MODES.get(value, 'unknown')})"
    if name == "dram_scan_size":
        return f"{value} MB"
    return str(value) if value < 0 else f"0x{value:x}"


def format_fields(fields):
    """Lines of 'name = value' for a read() result."""
    return [f"{k:<26} = {format_value(k, v)}" for k, v in fields.items()]
