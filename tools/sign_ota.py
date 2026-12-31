#!/usr/bin/env python3
"""Portable cross-platform ESPSIGN1 OTA & OPCLD001 grant signer using PEM keys.

Supports both K1 (src/ota_public_key.inc) and K2 (src/ota_next_public_key.inc).
Uses Python `cryptography` when installed, otherwise falls back to `openssl` CLI.

Examples:
    python tools/sign_ota.py --image build/usb_host_probe.bin --out OnePrint-0.5.20.espota
    python tools/sign_ota.py --grant OPCLD001:7:<64hex> --approve
    python tools/sign_ota.py --self-test
"""
import argparse
import hashlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

P256_SPKI_PREFIX = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200")
GRANT_RE = re.compile(r"^OPCLD001:(1|3|5|7|9|11|13|15):([0-9a-f]{64})$")


def find_openssl(explicit=""):
    candidates = [
        explicit,
        shutil.which("openssl") or "",
        r"C:\Program Files\Git\usr\bin\openssl.exe",
        r"D:\Program Files\Git\usr\bin\openssl.exe",
    ]
    for c in candidates:
        if c and Path(c).is_file():
            return c
    return ""


def raw_signature_from_der(der):
    if len(der) < 8 or der[0] != 0x30:
        raise ValueError("not a DER signature")
    at = 2 if der[1] < 0x80 else 2 + (der[1] & 0x7F)
    if der[at] != 0x02:
        raise ValueError("bad DER r")
    rlen = der[at + 1]
    r = der[at + 2:at + 2 + rlen]
    at = at + 2 + rlen
    if der[at] != 0x02:
        raise ValueError("bad DER s")
    slen = der[at + 1]
    s = der[at + 2:at + 2 + slen]
    r = r.lstrip(b"\x00").rjust(32, b"\x00")
    s = s.lstrip(b"\x00").rjust(32, b"\x00")
    if len(r) != 32 or len(s) != 32:
        raise ValueError("signature is not P-256")
    return r + s


def load_anchors():
    src = Path(__file__).resolve().parents[1] / "src"
    anchors = []
    for label, fname in (("K1", "ota_public_key.inc"), ("K2", "ota_next_public_key.inc")):
        p = src / fname
        if p.exists():
            raw = bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}\b", p.read_text(encoding="utf-8")))
            if len(raw) == 65 and raw[0] == 0x04:
                anchors.append((label, fname, raw))
    return anchors


def sign_bytes(message, key_path, openssl_bin="", check_anchor=True):
    anchors = load_anchors() if check_anchor else []
    try:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

        priv = serialization.load_pem_private_key(Path(key_path).read_bytes(), password=None)
        raw_pub = priv.public_key().public_bytes(
            serialization.Encoding.X962,
            serialization.PublicFormat.UncompressedPoint,
        )
        matched = None
        if check_anchor:
            for label, fname, expected in anchors:
                if raw_pub == expected:
                    matched = f"{label}:{fname}"
                    break
            if not matched:
                raise ValueError("private key does not match ota_public_key.inc or ota_next_public_key.inc")
        der = priv.sign(message, ec.ECDSA(hashes.SHA256()))
        r, s = decode_dss_signature(der)
        return r.to_bytes(32, "big") + s.to_bytes(32, "big"), matched or "unchecked"
    except ImportError:
        pass

    ossl = find_openssl(openssl_bin)
    if not ossl:
        raise RuntimeError("neither Python cryptography nor openssl CLI is available")
    spki = subprocess.check_output([ossl, "pkey", "-in", str(key_path), "-pubout", "-outform", "DER"])
    if len(spki) != len(P256_SPKI_PREFIX) + 65 or not spki.startswith(P256_SPKI_PREFIX):
        raise ValueError("key is not an uncompressed ECDSA P-256 private key")
    raw_pub = spki[len(P256_SPKI_PREFIX):]
    matched = None
    if check_anchor:
        for label, fname, expected in anchors:
            if raw_pub == expected:
                matched = f"{label}:{fname}"
                break
        if not matched:
            raise ValueError("private key does not match ota_public_key.inc or ota_next_public_key.inc")
    der = subprocess.check_output([ossl, "dgst", "-sha256", "-sign", str(key_path)], input=message)
    return raw_signature_from_der(der), matched or "unchecked"


def sign_image(image_path, out_path, key_path, openssl_bin="", check_anchor=True):
    data = Path(image_path).read_bytes()
    if len(data) < 4096 or len(data) > 4 * 1024 * 1024 or data[0] != 0xE9 or data[288:305] != b"ESPPRINT/N16R8/1\x00":
        raise ValueError("expected real hardware application image (ESPPRINT/N16R8/1)")
    digest = hashlib.sha256(data[:-32]).digest()
    if digest != data[-32:]:
        raise ValueError("invalid ESP image SHA-256 checksum")
    header = b"ESPSIGN1" + data[48:80] + struct.pack("<I", len(data)) + digest
    if len(header) != 76:
        raise RuntimeError("internal error: malformed ESPSIGN1 header")
    sig, matched = sign_bytes(header, key_path, openssl_bin, check_anchor)
    if len(sig) != 64:
        raise RuntimeError("unexpected ECDSA signature length")
    dest = Path(out_path) if out_path else Path(image_path).with_suffix(".espota")
    if dest.exists():
        raise FileExistsError(f"refusing to overwrite existing output: {dest}")
    dest.write_bytes(header + sig + data)
    return dest, matched


def sign_grant(request, key_path, openssl_bin="", check_anchor=True):
    m = GRANT_RE.match(request.strip())
    if not m:
        raise ValueError("expected OPCLD001:<1|3|5|7|9|11|13|15>:<64 lowercase hex>")
    flags = int(m.group(1))
    nonce = bytes.fromhex(m.group(2))
    msg = b"OPCLD001" + nonce + bytes([flags])
    sig, matched = sign_bytes(msg, key_path, openssl_bin, check_anchor)
    return sig.hex(), matched


def self_test():
    ossl = find_openssl()
    with tempfile.TemporaryDirectory() as td:
        kp = Path(td) / "k.pem"
        if ossl:
            subprocess.check_call(
                [ossl, "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(kp)],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
        else:
            from cryptography.hazmat.primitives import serialization
            from cryptography.hazmat.primitives.asymmetric import ec
            priv = ec.generate_private_key(ec.SECP256R1())
            kp.write_bytes(priv.private_bytes(
                serialization.Encoding.PKCS8,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            ))
        img = bytearray(4096)
        img[0] = 0xE9
        img[48:54] = b"0.5.20"
        img[288:305] = b"ESPPRINT/N16R8/1\x00"
        img[-32:] = hashlib.sha256(img[:-32]).digest()
        img_p = Path(td) / "app.bin"
        out_p = Path(td) / "app.espota"
        img_p.write_bytes(img)
        dest, _ = sign_image(img_p, out_p, kp, ossl, check_anchor=False)
        assert dest.stat().st_size == 140 + 4096
        grant_sig, _ = sign_grant("OPCLD001:7:" + "ab" * 32, kp, ossl, check_anchor=False)
        assert len(grant_sig) == 128
    print("sign_ota: self-test passed")


def main():
    p = argparse.ArgumentParser(description="Portable ESPSIGN1 OTA & OPCLD001 grant signer.")
    p.add_argument("--image", type=Path, help="Hardware ESP32 app image (.bin)")
    p.add_argument("--out", type=Path, help="Output .espota path")
    p.add_argument("--grant", help="Sign a one-use OPCLD001:<flags>:<64hex> workbench grant")
    p.add_argument("--approve", action="store_true", help="Required with --grant")
    p.add_argument("--key", type=Path, default=Path.home() / ".oneprint" / "ota.pem",
                   help="ECDSA P-256 PEM private key (default: ~/.oneprint/ota.pem)")
    p.add_argument("--openssl", default="", help="Optional path to openssl binary")
    p.add_argument("--skip-anchor-check", action="store_true", help="Testing only")
    p.add_argument("--self-test", action="store_true")
    a = p.parse_args()

    if a.self_test:
        self_test()
        return 0
    if a.grant:
        if not a.approve:
            p.error("--approve is required with --grant")
        sig_hex, _ = sign_grant(a.grant, a.key, a.openssl, not a.skip_anchor_check)
        print(sig_hex)
        return 0
    if not a.image:
        p.error("--image, --grant, or --self-test is required")
    dest, matched = sign_image(a.image, a.out, a.key, a.openssl, not a.skip_anchor_check)
    print(f"Signed ({matched}): {dest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
