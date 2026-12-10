#!/usr/bin/env python3
"""Verify an ESPSIGN1 .espota package against src/ota_public_key.inc.

Usage: python verify_ota.py <package.espota> <ota_public_key.inc>
Exit 0 only when the header, image digest, version field and P-256 signature
all match. Mirrors ota_signed_header() in src/ota_signature.c.
"""
import hashlib
import re
import sys
from pathlib import Path

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    pkg = Path(sys.argv[1]).read_bytes()
    inc = Path(sys.argv[2]).read_text(encoding="utf-8")
    pub = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", inc))
    if len(pkg) < 140 + 4096 or len(pub) != 65 or pub[0] != 4:
        print("bad package or public key length")
        return 1
    header, sig, image = pkg[:76], pkg[76:140], pkg[140:]
    version = header[8:40].split(b"\0", 1)[0].decode("ascii", "replace")
    stated = int.from_bytes(header[40:44], "little")
    digest = header[44:76]
    checks = {
        "magic": header[:8] == b"ESPSIGN1",
        "stated == image size": stated == len(image),
        "digest == image tail": digest == image[-32:],
        "sha256(image) == digest": hashlib.sha256(image[:-32]).digest() == digest,
        "header version == image version": header[8:40] == image[48:80],
    }
    for name, ok in checks.items():
        print(f"{name}: {'OK' if ok else 'FAIL'}")
    x = int.from_bytes(pub[1:33], "big")
    y = int.from_bytes(pub[33:65], "big")
    key = ec.EllipticCurvePublicNumbers(x, y, ec.SECP256R1()).public_key()
    # ESPSIGN1 stores the raw P-256 r||s signature (PSA/.NET format);
    # cryptography's verify() expects the DER SEQUENCE form.
    der = encode_dss_signature(int.from_bytes(sig[:32], "big"), int.from_bytes(sig[32:], "big"))
    try:
        key.verify(der, header, ec.ECDSA(hashes.SHA256()))
        print("P-256 signature: OK")
        checks["signature"] = True
    except InvalidSignature:
        print("P-256 signature: INVALID")
        checks["signature"] = False
    print(f"version={version!r} image_size={len(image)}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
