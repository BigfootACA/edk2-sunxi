#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Validate and post-process the edk2 FD for the sunxi boot chain.

FD layout (offsets from the start of the FD, which is loaded at 0x4a000000):

    0x000000  spare_boot_head_t: first word is `b +0x1000`, magic "uboot",
              dtb_offset (0x4f0) == 0x200000; the rest up to 0x1000 is padding
    0x001000  firmware volume ("_FVH" at FV offset 0x28), up to 0x1ff000
    0x1ff000  hole of uniform 0x00 or 0xff (the vendor boot0 may write boot
              parameters here)
    0x200000  device tree blob (big-endian magic 0xd00dfeed), 0xff padding
              up to the FD end

GenFds pads unused FD space with 0xff (erase polarity 1).
"""

import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from sunxi import SunxiError, headers, run_command  # noqa: E402

FD_BASE = 0x4A000000
JUMP_TO_FV = 0x14000400  # AArch64 `b +0x1000`
FV_OFFSET = 0x1000
FV_LENGTH_OFFSET = 0x20  # EFI_FIRMWARE_VOLUME_HEADER.FvLength (u64)
FV_SIGNATURE_OFFSET = 0x28
FV_SIGNATURE = b"_FVH"
HOLE_START = 0x1FF000
DTB_OFFSET = 0x200000
PAD_BYTE = 0xFF
DTB_MAGIC = 0xD00DFEED
FDT_HEADER_SIZE = 0x28


def read_file(path):
    with open(path, "rb") as f:
        return f.read()


def write_file(path, data):
    tmp = f"{path}.tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def dtb_problems(dtb, limit):
    """Problems with a DTB blob that must fit in `limit` bytes."""
    if len(dtb) < FDT_HEADER_SIZE:
        return ["DTB magic 0xd00dfeed missing"]
    magic, totalsize = struct.unpack_from(">II", dtb)
    if magic != DTB_MAGIC:
        return ["DTB magic 0xd00dfeed missing"]
    problems = []
    if totalsize < FDT_HEADER_SIZE:
        problems.append("DTB totalsize is smaller than its header")
    if totalsize > len(dtb):
        problems.append(f"DTB is truncated (totalsize 0x{totalsize:x}, "
                        f"have 0x{len(dtb):x})")
    if totalsize > limit:
        problems.append(f"DTB totalsize 0x{totalsize:x} exceeds the DTB "
                        f"region (0x{limit:x} bytes)")
    return problems


def check_fd(fd, require_dtb=True):
    """Return (problems, info lines) for an FD image."""
    problems, info = [], [f"fd size 0x{len(fd):x}"]
    if len(fd) <= DTB_OFFSET:
        return [f"FD (0x{len(fd):x} bytes) is not larger than the DTB "
                f"offset 0x{DTB_OFFSET:x}"], info
    info[0] += f", DTB region 0x{len(fd) - DTB_OFFSET:x} bytes"

    head = headers.BOOT_HEAD
    if not head.matches(fd):
        problems.append("boot head magic 'uboot' missing at offset 4")
    else:
        fields = head.read(fd)
        info += [f"{k} = {headers.format_value(k, fields[k])}"
                 for k in ("run_addr", "dtb_offset", "dram_scan_size")]
        if fields["jump"] != JUMP_TO_FV:
            problems.append(f"first word is 0x{fields['jump']:08x}, expected "
                            f"0x{JUMP_TO_FV:08x} (b +0x1000)")
        if fields["run_addr"] != FD_BASE:
            problems.append(f"run_addr is 0x{fields['run_addr']:x}, "
                            f"expected 0x{FD_BASE:x}")
        if fields["dtb_offset"] != DTB_OFFSET:
            problems.append(f"dtb_offset is 0x{fields['dtb_offset']:x}, "
                            f"expected 0x{DTB_OFFSET:x}")

    sig_at = FV_OFFSET + FV_SIGNATURE_OFFSET
    if fd[sig_at:sig_at + 4] != FV_SIGNATURE:
        problems.append(f"no firmware volume ('_FVH') at 0x{FV_OFFSET:x}")
    else:
        fv_len = struct.unpack_from("<Q", fd, FV_OFFSET + FV_LENGTH_OFFSET)[0]
        if fv_len < FV_SIGNATURE_OFFSET + len(FV_SIGNATURE):
            problems.append("FV length does not include the FV signature")
        if FV_OFFSET + fv_len > HOLE_START:
            problems.append(f"FV (length 0x{fv_len:x}) overruns the hole "
                            f"at 0x{HOLE_START:x}")
    if len(set(fd[HOLE_START:DTB_OFFSET])) != 1 or fd[HOLE_START] not in (
            0, PAD_BYTE):
        problems.append(f"0x{HOLE_START:x}..0x{DTB_OFFSET:x} is not "
                        "uniformly 0x00 or 0xff")
    if require_dtb:
        problems += dtb_problems(fd[DTB_OFFSET:], len(fd) - DTB_OFFSET)
    return problems, info


def report(problems, info):
    for line in info:
        print(line)
    for problem in problems:
        print(f"error: {problem}", file=sys.stderr)
    if not problems:
        print("OK")
    return 1 if problems else 0


def cmd_check(args):
    return report(*check_fd(read_file(args.fd), not args.no_dtb))


def cmd_patch(args):
    fd = bytearray(read_file(args.fd))
    if len(fd) <= DTB_OFFSET:
        raise SunxiError(f"FD (0x{len(fd):x} bytes) is not larger than the "
                         f"DTB offset 0x{DTB_OFFSET:x}")
    if not headers.BOOT_HEAD.matches(fd):
        raise SunxiError("boot head magic 'uboot' missing at offset 4")
    if args.dtb:
        dtb = read_file(args.dtb)
        problems = dtb_problems(dtb, len(fd) - DTB_OFFSET)
        if problems:
            raise SunxiError(f"{args.dtb}: {'; '.join(problems)}")
        fd[DTB_OFFSET:] = bytes([PAD_BYTE]) * (len(fd) - DTB_OFFSET)
        fd[DTB_OFFSET:DTB_OFFSET + len(dtb)] = dtb
    headers.BOOT_HEAD.set(fd, "dtb_offset", DTB_OFFSET)
    status = report(*check_fd(bytes(fd), require_dtb=bool(args.dtb)))
    if status == 0:
        write_file(args.output or args.fd, bytes(fd))
    return status


def make_parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("check", help="validate the FD layout rules")
    p.add_argument("fd")
    p.add_argument("--no-dtb", action="store_true",
                   help="skip the DTB check (FD not patched yet)")
    p.set_defaults(func=cmd_check)

    p = sub.add_parser("patch", help="embed the DTB and set dtb_offset")
    p.add_argument("fd")
    p.add_argument("--dtb", help="DTB to place at 0x200000")
    p.add_argument("-o", "--output", help="output file (default: in place)")
    p.set_defaults(func=cmd_patch)
    return ap


def main(argv=None):
    args = make_parser().parse_args(argv)
    return run_command(args.func, args)


if __name__ == "__main__":
    sys.exit(main())
