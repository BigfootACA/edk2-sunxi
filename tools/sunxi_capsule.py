#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Make a signed UEFI FMP capsule from a boot_package.fex.

    sunxi_capsule.py version
        print the numeric firmware version of the tree (build.sh passes it
        to the build as FIRMWARE_REVISION and writes out/<board>/fmp_version)
    sunxi_capsule.py make -d <board> [-o out.cap]
        out/<board>/boot_package.fex -> out/<board>/boot_package.cap
        The package must contain the FD recorded in fmp_version. For an
        independently built package, supply its revision with --fw-version.

Version (UINT32: FMP/ESRT version and the EFI FirmwareRevision):
    bits 31..24 MAJOR, 23..16 MINOR of the newest vMAJOR.MINOR git tag
    reachable from HEAD (vMAJOR.MINOR.PATCH tags are ignored), bits 15..0
    the commits since that tag. Without such a tag: 0.0 and the commits on
    HEAD; without git or commits: 0. New tags must raise MAJOR.MINOR, and a
    tag may carry at most 0xFFFF commits, or versions stop growing.
    The firmware's lowest supported version is its own version, so a capsule
    older than the running firmware is refused (no rollback; reinstalling
    the same version is allowed). The capsule's LSV is its version too.

Signing defaults to the EDK II test keys (edk2 BaseTools Pkcs7Sign:
TestCert.pem signer, TestSub.pub.pem, TestRoot.pub.pem), which the firmware
trusts unless it was built with -D SUNXI_FMP_CERT=<.inc> for other keys.
FmpDxe reports test-key capsules (PcdTestKeyUsed); never ship them.

Apply (capsule on disk): copy the .cap into \\EFI\\UpdateCapsule\\ on the
ESP, set OsIndications (NV+BS+RT) bit 2
(EFI_OS_INDICATIONS_FILE_CAPSULE_DELIVERY_SUPPORTED), reboot. Before
booting, the firmware loads and deletes the files, updates the boot package
and resets. From the UEFI Shell:
    setvar OsIndications -guid 8be4df61-93ca-11d2-aa0d-00e098032b8c
           -nv -bs -rt =0400000000000000
"""

import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from sunxi import SunxiError, headers, run_command, toc1  # noqa: E402
from sunxi.media import DISK_PACKAGE_MAX_SIZE as PACKAGE_MAX_SIZE  # noqa: E402
from sunxi_fd_post import check_fd  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EDK2 = os.path.join(ROOT, "edk2")
BASETOOLS_PY = os.path.join(EDK2, "BaseTools", "Source", "Python")
PKCS7_DIR = os.path.join(BASETOOLS_PY, "Pkcs7Sign")
GENERATE_CAPSULE = os.path.join(BASETOOLS_PY, "Capsule", "GenerateCapsule.py")
VERSION_FILE = "fmp_version"


def git(*args):
    return subprocess.run(["git", "-C", ROOT, *args], check=True,
                          capture_output=True, text=True).stdout.strip()


def fmp_version():
    """The version rule in the module docstring."""
    try:
        desc = git("describe", "--tags", "--long", "--match", "v[0-9]*.[0-9]*",
                   "--exclude", "v*.*.*", "HEAD")
    except (OSError, subprocess.CalledProcessError):
        desc = None
    if desc is None:
        try:
            return min(int(git("rev-list", "--count", "HEAD")), 0xFFFF)
        except (OSError, subprocess.CalledProcessError, ValueError):
            return 0
    m = re.fullmatch(r"v(\d+)\.(\d+)-(\d+)-g[0-9a-f]+", desc)
    if not m or int(m[1]) > 0xFF or int(m[2]) > 0xFF:
        raise SunxiError(f"tag {desc!r} does not fit vMAJOR.MINOR "
                         "(MAJOR, MINOR <= 255)")
    return (int(m[1]) << 24) | (int(m[2]) << 16) | min(int(m[3]), 0xFFFF)


def board_setting(board, name):
    conf = os.path.join(ROOT, "configs", f"{board}.conf")
    try:
        with open(conf, encoding="utf-8") as f:
            match = re.search(rf"^{name}=(\S+)", f.read(), re.M)
    except FileNotFoundError:
        raise SunxiError(f"unknown board {board!r} (no {conf})") from None
    if not match:
        raise SunxiError(f"{conf}: no {name}")
    return match[1]


def board_fmp_guid(board):
    """SUNXI_FMP_GUID from the board .dsc named in configs/<board>.conf."""
    dsc = board_setting(board, "DSC_FILE")
    with open(os.path.join(ROOT, dsc), encoding="utf-8") as f:
        guid = re.search(r"^\s*DEFINE\s+SUNXI_FMP_GUID\s*=\s*([0-9a-fA-F-]{36})",
                         f.read(), re.M)
    if not guid:
        raise SunxiError(f"{dsc}: no SUNXI_FMP_GUID")
    return guid[1]


def check_package(buf):
    """Check the disk window, TOC1 layout and the embedded edk2-sunxi FD."""
    if len(buf) > PACKAGE_MAX_SIZE:
        raise SunxiError(f"boot_package is 0x{len(buf):x} bytes, the boot "
                         f"medium holds 0x{PACKAGE_MAX_SIZE:x}")
    problems = toc1.verify(buf)
    if problems:
        raise SunxiError("invalid boot_package: " + "; ".join(problems))
    pkg = toc1.parse(buf)
    if not 1 <= len(pkg.items) <= 32:  # SunxiBootPackageFmpDeviceLib
        raise SunxiError("expected 1..32 boot_package items")
    for name in ("u-boot", "monitor"):
        if sum(it.name == name for it in pkg.items) != 1:
            raise SunxiError(f"expected exactly one {name!r} item")
    fd = pkg.item("u-boot").data
    problems, _ = check_fd(fd)
    if problems:
        raise SunxiError("invalid u-boot item: " + "; ".join(problems))
    if not headers.MONITOR_HEAD.matches(pkg.item("monitor").data):
        raise SunxiError("monitor item has no BL31 head")
    return fd


def read_version_file(board, fd):
    """Only infer the revision if it belongs to the packaged FD."""
    directory = os.path.join(ROOT, "out", board)
    path = os.path.join(directory, VERSION_FILE)
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
        version = int(lines[0].split()[0], 0)
    except (FileNotFoundError, IndexError, ValueError):
        raise SunxiError(f"no version in {path}: build the board with "
                         "build.sh or pass --fw-version") from None
    if len(lines) == 1:
        # Older builds only recorded the version and build identifier.
        platform = board_setting(board, "PLATFORM_NAME")
        try:
            with open(os.path.join(directory, platform + "_EFI.fd"), "rb") as f:
                matches = f.read() == fd
        except FileNotFoundError:
            matches = False
    else:
        matches = lines[1:] == ["fd-sha256=" + hashlib.sha256(fd).hexdigest()]
    if not matches:
        raise SunxiError(f"boot_package FD does not match {path}: rebuild "
                         "without --skip-vendor or specify --fw-version "
                         "for the supplied package")
    return version


def generate_capsule(args, *extra):
    env = dict(os.environ)
    env["PYTHONPATH"] = BASETOOLS_PY
    certs = ["--signer-private-cert", args.signer_private_cert,
             "--other-public-cert", args.other_public_cert,
             "--trusted-public-cert", args.trusted_public_cert]
    subprocess.run([sys.executable, GENERATE_CAPSULE, *extra, *certs],
                   check=True, env=env)


def verify_capsule(path, trusted_cert, guid, version, payload, lsv=None):
    """Check a capsule as the firmware will: one FMP image for `guid`, a
    PKCS#7 signature over (image || MonotonicCount) that chains to
    `trusted_cert`, the payload header version, and the payload itself.
    Certificate validity dates are not checked (the firmware does not
    either; the EDK II test certificates expired in 2017), which is why
    GenerateCapsule --decode is not used."""
    import uuid
    sys.path.insert(0, BASETOOLS_PY)
    from Common.Edk2.Capsule.FmpPayloadHeader import FmpPayloadHeaderClass
    from Common.Uefi.Capsule.FmpAuthHeader import FmpAuthHeaderClass
    from Common.Uefi.Capsule.FmpCapsuleHeader import FmpCapsuleHeaderClass
    from Common.Uefi.Capsule.UefiCapsuleHeader import UefiCapsuleHeaderClass

    with open(path, "rb") as f:
        buf = f.read()
    fmp = FmpCapsuleHeaderClass()
    fmp.Decode(UefiCapsuleHeaderClass().Decode(buf))
    image = fmp.GetFmpCapsuleImageHeader(0)
    if (fmp.PayloadItemCount != 1 or fmp.EmbeddedDriverCount != 0 or
            image.UpdateImageTypeId != uuid.UUID(guid)):
        raise SunxiError(f"{path}: not a single-image capsule for {guid}")
    auth = FmpAuthHeaderClass()
    signed = auth.Decode(image.Payload)
    fd, content = tempfile.mkstemp(suffix=".bin", dir=os.path.dirname(path))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(signed + auth.MonotonicCount.to_bytes(8, "little"))
        result = subprocess.run(
            ["openssl", "smime", "-verify", "-inform", "DER", "-binary",
             "-content", content, "-CAfile", trusted_cert, "-no_check_time",
             "-purpose", "any", "-out", os.devnull],
            input=auth.CertData, capture_output=True)
    finally:
        os.unlink(content)
    if result.returncode != 0:
        raise SunxiError(f"{path}: signature does not verify with "
                         f"{trusted_cert}: {result.stderr.decode().strip()}")
    header = FmpPayloadHeaderClass()
    if (header.Decode(signed) != payload or header.FwVersion != version or
            header.LowestSupportedVersion != (version if lsv is None else lsv)):
        raise SunxiError(f"{path}: payload, version or LSV differs")


def cmd_version(args):
    print(f"0x{fmp_version():08x}")


def cmd_make(args):
    package = args.package or os.path.join(ROOT, "out", args.board,
                                           "boot_package.fex")
    output = args.output or os.path.join(ROOT, "out", args.board,
                                         "boot_package.cap")
    if os.path.exists(output) and os.path.samefile(package, output):
        raise SunxiError("capsule output must differ from the boot package")
    with open(package, "rb") as f:
        buf = f.read()
    fd = check_package(buf)
    guid = args.guid or board_fmp_guid(args.board)
    version = (args.fw_version if args.fw_version is not None
               else read_version_file(args.board, fd))
    lsv = args.lsv if args.lsv is not None else version
    if not (0 <= lsv <= 0xFFFFFFFF and 0 <= version <= 0xFFFFFFFF):
        raise SunxiError("--lsv and --fw-version must be unsigned 32-bit values")
    if os.path.samefile(args.trusted_public_cert, os.path.join(
            PKCS7_DIR, "TestRoot.pub.pem")):
        print("warning: signed with the EDK II TEST keys", file=sys.stderr)

    # Publish only the exact, verified image. Keep any previous output
    # intact on a signing error, interrupted build or failed verification.
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(output))) as tmp:
        candidate = os.path.join(tmp, "boot_package.cap")
        try:
            # PlatformBm processes a disk capsule immediately, without
            # CAPSULE_FLAGS_PERSIST_ACROSS_RESET.
            generate_capsule(args, "--encode", "--guid", guid,
                             "--fw-version", f"0x{version:08x}",
                             "--lsv", f"0x{lsv:08x}", "-o", candidate, package)
        except subprocess.CalledProcessError as exc:
            raise SunxiError(f"GenerateCapsule failed ({exc.returncode})") from exc
        verify_capsule(candidate, args.trusted_public_cert, guid, version, buf, lsv)
        os.replace(candidate, output)
    print(f"wrote {output}: {args.board} boot package, FMP {guid}, "
          f"version 0x{version:08x}, lsv 0x{lsv:08x}")


def make_parser():
    ap = argparse.ArgumentParser(
        description=__doc__.split("\n\n")[0],
        epilog=__doc__.split("\n\n", 1)[1],
        formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("version", help="print the firmware version number")
    p.set_defaults(func=cmd_version)

    p = sub.add_parser("make", help="signed capsule from a boot_package.fex")
    p.add_argument("-d", "--board", required=True,
                   help="board name as in configs/ (build.sh -l)")
    p.add_argument("--package", help="default out/<board>/boot_package.fex")
    p.add_argument("-o", "--output", help="default out/<board>/boot_package.cap")
    p.add_argument("--guid", help="FMP ImageTypeId (default: the board's "
                   "SUNXI_FMP_GUID)")
    p.add_argument("--fw-version", type=lambda s: int(s, 0),
                   help="default: out/<board>/fmp_version from build.sh")
    p.add_argument("--lsv", type=lambda s: int(s, 0),
                   help="lowest supported version (default: --fw-version)")
    p.add_argument("--signer-private-cert",
                   default=os.path.join(PKCS7_DIR, "TestCert.pem"))
    p.add_argument("--other-public-cert",
                   default=os.path.join(PKCS7_DIR, "TestSub.pub.pem"))
    p.add_argument("--trusted-public-cert",
                   default=os.path.join(PKCS7_DIR, "TestRoot.pub.pem"))
    p.set_defaults(func=cmd_make)
    return ap


def main(argv=None):
    args = make_parser().parse_args(argv)
    return run_command(args.func, args)


if __name__ == "__main__":
    sys.exit(main())
