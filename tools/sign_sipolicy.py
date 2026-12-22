#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Sign a binary Code Integrity policy (SiPolicy.bin) as SiPolicy.p7b.

Windows Code Integrity accepts a signed policy only as PKCS#7 SignedData
version 1, which is what `signtool sign /p7 . /p7co 1.3.6.1.4.1.311.79.1`
produces. `openssl cms` writes version 3 when the content type is not
id-data (RFC 5652 5.1). CI then treats the policy as unauthorized and
logs nothing. The outer version is not covered by the signature, so this
tool signs with openssl and then sets the version to 1.

Usage: sign_sipolicy.py SiPolicy.bin SIGNER.cer SIGNER.key SiPolicy.p7b
"""

import subprocess
import sys

POLICY_OID = "1.3.6.1.4.1.311.79.1"


def der_len(data, pos):
    """Return (length, header end) of the DER length field at data[pos]."""
    first = data[pos]
    if first < 0x80:
        return first, pos + 1
    count = first & 0x7F
    return int.from_bytes(data[pos + 1:pos + 1 + count], "big"), pos + 1 + count


def set_signeddata_version(blob, version):
    """Rewrite SignedData.version inside a DER ContentInfo in place."""
    # ContentInfo ::= SEQUENCE { contentType OID, [0] EXPLICIT SignedData }
    if blob[0] != 0x30:
        raise ValueError("not a DER SEQUENCE")
    _, pos = der_len(blob, 1)
    if blob[pos] != 0x06:
        raise ValueError("ContentInfo has no contentType")
    oid_len, oid_end = der_len(blob, pos + 1)
    pos = oid_end + oid_len
    if blob[pos] != 0xA0:
        raise ValueError("ContentInfo has no [0] content")
    _, pos = der_len(blob, pos + 1)
    if blob[pos] != 0x30:
        raise ValueError("SignedData is not a SEQUENCE")
    _, pos = der_len(blob, pos + 1)
    if blob[pos:pos + 2] != b"\x02\x01":
        raise ValueError("SignedData.version is not a one-byte INTEGER")
    old = blob[pos + 2]
    blob[pos + 2] = version
    return old


def main(argv):
    if len(argv) != 5:
        sys.stderr.write(__doc__)
        return 2
    policy, cert, key, out = argv[1:]
    signed = subprocess.run(
        ["openssl", "cms", "-sign", "-binary", "-nodetach", "-nosmimecap",
         "-outform", "DER", "-md", "sha256", "-econtent_type", POLICY_OID,
         "-in", policy, "-signer", cert, "-inkey", key],
        check=True, stdout=subprocess.PIPE).stdout
    blob = bytearray(signed)
    old = set_signeddata_version(blob, 1)
    with open(out, "wb") as f:
        f.write(blob)
    print(f"{out}: {len(blob)} bytes, SignedData version {old} -> 1")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
