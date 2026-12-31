#!/usr/bin/env python3
"""Verify an ESPSIGN1 .espota package against src/ota_public_key.inc (+ optional ota_next_public_key.inc).

Usage: python verify_ota.py <package.espota> <ota_public_key.inc> [extra_anchor.inc ...]
Exit 0 only when the header, image digest, version field and P-256 signature
all match. Mirrors ota_signed_header() in src/ota_signature.c.
"""
import base64
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

P256_SPKI_PREFIX = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200")


def der_int(raw: bytes) -> bytes:
    v = raw.lstrip(b"\x00") or b"\x00"
    if v[0] & 0x80:
        v = b"\x00" + v
    return bytes([0x02, len(v)]) + v


def raw_to_der(sig: bytes) -> bytes:
    body = der_int(sig[:32]) + der_int(sig[32:])
    return bytes([0x30, len(body)]) + body


def find_openssl() -> str:
    for c in (
        shutil.which("openssl") or "",
        r"C:\Program Files\Git\usr\bin\openssl.exe",
        r"D:\Program Files\Git\usr\bin\openssl.exe",
    ):
        if c and Path(c).is_file():
            return c
    return ""


def verify_p256(pub: bytes, header: bytes, sig: bytes) -> bool:
    try:
        from cryptography.exceptions import InvalidSignature
        from cryptography.hazmat.primitives import hashes
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature

        x = int.from_bytes(pub[1:33], "big")
        y = int.from_bytes(pub[33:65], "big")
        key = ec.EllipticCurvePublicNumbers(x, y, ec.SECP256R1()).public_key()
        der = encode_dss_signature(int.from_bytes(sig[:32], "big"), int.from_bytes(sig[32:], "big"))
        try:
            key.verify(der, header, ec.ECDSA(hashes.SHA256()))
            return True
        except InvalidSignature:
            return False
    except ImportError:
        pass

    ossl = find_openssl()
    if not ossl:
        raise RuntimeError("neither Python cryptography nor openssl CLI is available")
    spki = P256_SPKI_PREFIX + pub
    pem = (
        "-----BEGIN PUBLIC KEY-----\n"
        + base64.encodebytes(spki).decode("ascii")
        + "-----END PUBLIC KEY-----\n"
    ).encode("ascii")
    der = raw_to_der(sig)
    with tempfile.TemporaryDirectory() as td:
        pub_p = Path(td) / "pub.pem"
        sig_p = Path(td) / "sig.der"
        pub_p.write_bytes(pem)
        sig_p.write_bytes(der)
        res = subprocess.run(
            [ossl, "dgst", "-sha256", "-verify", str(pub_p), "-signature", str(sig_p)],
            input=header,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        return res.returncode == 0


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    pkg = Path(sys.argv[1]).read_bytes()
    anchor_paths = [Path(a) for a in sys.argv[2:]]
    if len(anchor_paths) == 1 and anchor_paths[0].name == "ota_public_key.inc":
        nxt = anchor_paths[0].with_name("ota_next_public_key.inc")
        if nxt.exists():
            anchor_paths.append(nxt)

    anchors = []
    for ap in anchor_paths:
        inc = ap.read_text(encoding="utf-8")
        pub = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", inc))
        if len(pub) != 65 or pub[0] != 4:
            print(f"bad public key length in {ap}")
            return 1
        anchors.append((ap.name, pub))

    if len(pkg) < 140 + 4096:
        print("bad package length")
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

    matched = None
    for name, pub in anchors:
        if verify_p256(pub, header, sig):
            matched = name
            break
    if matched:
        print(f"P-256 signature: OK ({matched})")
        checks["signature"] = True
    else:
        print("P-256 signature: INVALID")
        checks["signature"] = False
    print(f"version={version!r} image_size={len(image)}")
    return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
