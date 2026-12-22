#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Inspect, unpack, pack and patch Allwinner boot_package (TOC1) images.

package.cfg format (paths relative to the cfg file):

    [package]
    item=u-boot, u-boot.bin
    item=monitor, monitor.bin
    item=scp, scp.bin

An item line may carry extra attributes (encrypt, type, run_addr, index) and
the [package] section the header words (serial_num, status, version_main,
version_sub); `unpack` only writes the ones that differ from the default.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from sunxi import SunxiError, headers, run_command, toc1  # noqa: E402

HEAD_ATTRS = ("serial_num", "status", "version_main", "version_sub")
ITEM_ATTRS = {"encrypt": 0, "type": toc1.ITEM_TYPE_BIN, "run_addr": 0,
              "index": 0}


def read_package(path):
    with open(path, "rb") as f:
        return f.read()


def write_file(path, data):
    with open(path, "wb") as f:
        f.write(data)


def parse_cfg(path):
    """Read a package.cfg and the item files it references."""
    base = os.path.dirname(os.path.abspath(path))
    pkg = toc1.Toc1Package()
    in_section = False
    with open(path, encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line[0] in ";#":
                continue
            where = f"{path}:{lineno}"
            if line.startswith("["):
                if line != "[package]":
                    raise SunxiError(f"{where}: unknown section {line}")
                in_section = True
                continue
            key, sep, value = line.partition("=")
            key = key.strip()
            if not in_section or not sep:
                raise SunxiError(f"{where}: expected 'key=value' inside "
                                 "[package]")
            try:
                if key in HEAD_ATTRS:
                    setattr(pkg, key, int(value, 0))
                elif key == "item":
                    name, fname, *attrs = [p.strip() for p in value.split(",")]
                    with open(os.path.join(base, fname), "rb") as g:
                        item = toc1.Toc1Item(name, g.read())
                    for attr in attrs:
                        akey, _, aval = attr.partition("=")
                        if akey.strip() not in ITEM_ATTRS:
                            raise SunxiError(f"unknown attribute {attr!r}")
                        setattr(item, akey.strip(), int(aval, 0))
                    pkg.items.append(item)
                else:
                    raise SunxiError(f"unknown key {key!r}")
            except (ValueError, SunxiError) as exc:
                raise SunxiError(f"{where}: {exc}") from exc
    return pkg


def format_cfg(pkg, files):
    """Render package.cfg text; `files` maps item name -> file name."""
    lines = ["[package]"]
    lines += [f"{k}=0x{getattr(pkg, k):x}" for k in HEAD_ATTRS
              if getattr(pkg, k)]
    for it in pkg.items:
        attrs = "".join(f", {k}=0x{getattr(it, k):x}"
                        for k, default in ITEM_ATTRS.items()
                        if getattr(it, k) != default)
        lines.append(f"item={it.name}, {files[it.name]}{attrs}")
    return "\n".join(lines) + "\n"


def cmd_info(args):
    buf = read_package(args.package)
    pkg = toc1.parse(buf)
    problems = toc1.verify(buf)
    print(f"{args.package}: {len(buf)} bytes, valid_len 0x{pkg.valid_len:x}, "
          f"{len(pkg.items)} items")
    print(f"add_sum 0x{pkg.add_sum:08x} "
          f"({'bad' if any('add_sum' in p for p in problems) else 'ok'}), "
          f"serial_num {pkg.serial_num}, status {pkg.status}, "
          f"version {pkg.version_main}.{pkg.version_sub}")
    print(f"{'#':>2} {'name':<12} {'offset':>10} {'length':>10} "
          f"{'enc':>3} {'type':>4} {'run_addr':>10} {'index':>5}")
    for i, it in enumerate(pkg.items):
        print(f"{i:>2} {it.name:<12} 0x{it.offset:08x} 0x{len(it.data):08x} "
              f"{it.encrypt:>3} {it.type:>4} 0x{it.run_addr:08x} {it.index:>5}")
    for it in pkg.items:
        for head in (headers.BOOT_HEAD, headers.MONITOR_HEAD):
            if head.matches(it.data):
                print(f"\n{it.name}: {head.name}")
                print("\n".join("  " + s for s in
                                headers.format_fields(head.read(it.data))))
    for problem in problems:
        print(f"problem: {problem}", file=sys.stderr)
    return 1 if problems else 0


def cmd_unpack(args):
    pkg = toc1.parse(read_package(args.package))
    files = {}
    for it in pkg.items:
        if "/" in it.name or it.name in files:
            raise SunxiError(f"cannot unpack item name {it.name!r}")
        files[it.name] = it.name + ".bin"
    os.makedirs(args.outdir, exist_ok=True)
    for it in pkg.items:
        write_file(os.path.join(args.outdir, files[it.name]), it.data)
    write_file(os.path.join(args.outdir, "package.cfg"),
               format_cfg(pkg, files).encode())
    if pkg.reserved != toc1.HEADER_RESERVED or any(
            it.reserved != toc1.ITEM_RESERVED for it in pkg.items):
        print("warning: non-zero reserved bytes are not kept in package.cfg",
              file=sys.stderr)
    print(f"unpacked {len(pkg.items)} items to {args.outdir}")


def cmd_pack(args):
    write_file(args.output, toc1.build(parse_cfg(args.cfg)))
    print(f"wrote {args.output}")


def cmd_swap(args):
    pkg = toc1.parse(read_package(args.package))
    with open(args.file, "rb") as f:
        data = f.read()
    try:
        pkg.item(args.item).data = data
        verb = "swapped"
    except SunxiError:
        if not args.add:
            raise
        pkg.items.append(toc1.Toc1Item(args.item, data))
        verb = "added"
    write_file(args.output, toc1.build(pkg))
    print(f"wrote {args.output} (item {args.item!r} {verb})")


def cmd_verify(args):
    problems = toc1.verify(read_package(args.package))
    for problem in problems:
        print(f"{args.package}: {problem}", file=sys.stderr)
    if not problems:
        print(f"{args.package}: OK")
    return 1 if problems else 0


def make_parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("info", help="show header, items and boot heads")
    p.add_argument("package")
    p.set_defaults(func=cmd_info)

    p = sub.add_parser("unpack", help="write items and package.cfg to a dir")
    p.add_argument("package")
    p.add_argument("outdir")
    p.set_defaults(func=cmd_unpack)

    p = sub.add_parser("pack", help="build a package from a package.cfg")
    p.add_argument("cfg")
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(func=cmd_pack)

    p = sub.add_parser("swap", help="swap in new data for one item")
    p.add_argument("package")
    p.add_argument("--item", required=True)
    p.add_argument("--file", required=True)
    p.add_argument("--add", action="store_true",
                   help="append the item if it is not yet in the package")
    p.add_argument("-o", "--output", required=True)
    p.set_defaults(func=cmd_swap)

    p = sub.add_parser("verify", help="check magic, alignment and add_sum")
    p.add_argument("package")
    p.set_defaults(func=cmd_verify)
    return ap


def main(argv=None):
    args = make_parser().parse_args(argv)
    return run_command(args.func, args)


if __name__ == "__main__":
    sys.exit(main())
