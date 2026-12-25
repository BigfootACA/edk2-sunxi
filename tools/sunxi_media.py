#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Place boot0 and boot_package on boot media at the vendor offsets.

Offsets: SD/eMMC boot0 at sector 256, UFS boot0 at sector 2064, package at
sector 24576 (512-byte sectors); SPI NOR boot0 at 0, package at 0x40000.
"""

import argparse
import os
import shlex
import stat
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from sunxi import media, run_command  # noqa: E402

BUILD_EPILOG = """\
WARNING: an sd/emmc/ufs image starts at device offset 0, so writing it to a
whole device with dd overwrites the partition table (sectors 0..255 are
zero). Use `layout` (or tools/flash.sh) to write boot0 and the package
individually instead.
"""


def read_file(path):
    with open(path, "rb") as f:
        return f.read()


def cmd_build(args):
    img = media.build_image(args.media, read_file(args.boot0),
                            read_file(args.package),
                            media.parse_size(args.spinor_size))
    with open(args.output, "wb") as f:
        f.write(img)
    print(f"wrote {args.output} ({len(img)} bytes, {args.media})")


def logical_block_size(dev):
    if not stat.S_ISBLK(os.fstat(dev.fileno()).st_mode):
        return media.SECTOR
    import fcntl  # not on Windows
    blksszget = 0x1268
    return struct.unpack("i", fcntl.ioctl(dev, blksszget, bytes(4)))[0]


def cmd_check(args):
    boot0, package = read_file(args.boot0), read_file(args.package)
    media.check_inputs(args.media, boot0, package)
    if args.device:
        with open(args.device, "rb") as dev:
            media.check_partitions(args.media, boot0, package, dev,
                                   logical_block_size(dev))
    print("OK")


def cmd_layout(args):
    lay = media.MEDIA[args.media]
    if args.porcelain:
        print(lay.boot0_file, lay.boot0_sector, media.PACKAGE_FILE,
              lay.package_sector)
        return
    device = shlex.quote(args.device) if args.device else "$DEV"
    notes, cmds = media.dd_commands(args.media, args.boot0 or lay.boot0_file,
                                    args.package or media.PACKAGE_FILE, device)
    print("\n".join(notes + cmds))


def make_parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    choices = list(media.MEDIA)

    p = sub.add_parser("build", help="build a raw media image",
                       epilog=BUILD_EPILOG,
                       formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--media", required=True, choices=choices)
    p.add_argument("--boot0", required=True)
    p.add_argument("--package", required=True)
    p.add_argument("-o", "--output", required=True)
    p.add_argument("--spinor-size", default="16M",
                   help="SPI NOR image size (default: 16M)")
    p.set_defaults(func=cmd_build)

    p = sub.add_parser("check", help="validate boot0/package for a media")
    p.add_argument("--media", required=True, choices=choices)
    p.add_argument("--boot0", required=True)
    p.add_argument("--package", required=True)
    p.add_argument("--device", help="disk or image: also check that no "
                                    "partition of it would be overwritten")
    p.set_defaults(func=cmd_check)

    p = sub.add_parser("layout", help="print the dd commands for a media")
    p.add_argument("--media", required=True, choices=choices)
    p.add_argument("--device", help="target device (default: $DEV)")
    p.add_argument("--boot0", help="boot0 file (default: vendor name)")
    p.add_argument("--package", help="package file (default: vendor name)")
    p.add_argument("--porcelain", action="store_true",
                   help="print 'boot0_file boot0_sector package_file "
                        "package_sector' for scripts")
    p.set_defaults(func=cmd_layout)
    return ap


def main(argv=None):
    args = make_parser().parse_args(argv)
    return run_command(args.func, args)


if __name__ == "__main__":
    sys.exit(main())
