#!/usr/bin/env python3
"""Regression tests for dual-anchor (K1 + exportable K2) ESPSIGN1 OTA signing & verification."""
import hashlib
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIGN_OTA = ROOT / "tools" / "sign_ota.py"
VERIFY_OTA = ROOT / "tools" / "verify_ota.py"


def make_synthetic_image(version: str = "0.5.20") -> bytes:
    img = bytearray(4096)
    img[0] = 0xE9
    vb = version.encode("ascii")
    img[48:48 + len(vb)] = vb
    img[288:305] = b"ESPPRINT/N16R8/1\x00"
    img[-32:] = hashlib.sha256(img[:-32]).digest()
    return bytes(img)


def gen_keypair(td: Path, name: str):
    import sign_ota
    ossl = sign_ota.find_openssl()
    pem = td / f"{name}.pem"
    inc = td / f"{name}.inc"
    subprocess.check_call(
        [ossl, "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(pem)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    spki = subprocess.check_output([ossl, "pkey", "-in", str(pem), "-pubout", "-outform", "DER"])
    raw_pub = spki[len(sign_ota.P256_SPKI_PREFIX):]
    assert len(raw_pub) == 65 and raw_pub[0] == 0x04
    inc.write_text(",".join(f"0x{b:02x}" for b in raw_pub) + "\n", encoding="ascii")
    return pem, inc


class DualAnchorOtaTests(unittest.TestCase):
    def test_source_and_anchors(self):
        src = (ROOT / "src" / "ota_signature.c").read_text(encoding="utf-8")
        self.assertIn('#include "ota_public_key.inc"', src)
        self.assertIn('#include "ota_next_public_key.inc"', src)
        k1 = bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}\b", (ROOT / "src" / "ota_public_key.inc").read_text()))
        k2 = bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}\b", (ROOT / "src" / "ota_next_public_key.inc").read_text()))
        self.assertEqual(len(k1), 65)
        self.assertEqual(len(k2), 65)
        self.assertEqual(k1[0], 0x04)
        self.assertEqual(k2[0], 0x04)
        self.assertNotEqual(k1, k2)

    def test_sign_and_verify_dual_anchors(self):
        subprocess.check_call([sys.executable, str(SIGN_OTA), "--self-test"])
        with tempfile.TemporaryDirectory() as td_s:
            td = Path(td_s)
            k1_pem, k1_inc = gen_keypair(td, "ota_public_key")
            k2_pem, k2_inc = gen_keypair(td, "ota_next_public_key")
            k3_pem, _ = gen_keypair(td, "untrusted")

            # Rename so verify_ota auto-discovers sibling ota_next_public_key.inc
            k1_named = td / "ota_public_key.inc"
            k2_named = td / "ota_next_public_key.inc"
            assert k1_inc == k1_named and k2_inc == k2_named

            img_p = td / "app.bin"
            img_p.write_bytes(make_synthetic_image("0.5.20"))

            # Sign with K1 -> verify_ota passes against ota_public_key.inc
            pkg1 = td / "k1.espota"
            subprocess.check_call([sys.executable, str(SIGN_OTA), "--image", str(img_p), "--out", str(pkg1), "--key", str(k1_pem), "--skip-anchor-check"])
            out1 = subprocess.check_output([sys.executable, str(VERIFY_OTA), str(pkg1), str(k1_named)], text=True)
            self.assertIn("P-256 signature: OK (ota_public_key.inc)", out1)

            # Sign with K2 -> verify_ota auto-checks sibling ota_next_public_key.inc and passes
            pkg2 = td / "k2.espota"
            subprocess.check_call([sys.executable, str(SIGN_OTA), "--image", str(img_p), "--out", str(pkg2), "--key", str(k2_pem), "--skip-anchor-check"])
            out2 = subprocess.check_output([sys.executable, str(VERIFY_OTA), str(pkg2), str(k1_named)], text=True)
            self.assertIn("P-256 signature: OK (ota_next_public_key.inc)", out2)

            # Sign with untrusted K3 -> verify_ota rejects
            pkg3 = td / "k3.espota"
            subprocess.check_call([sys.executable, str(SIGN_OTA), "--image", str(img_p), "--out", str(pkg3), "--key", str(k3_pem), "--skip-anchor-check"])
            rc = subprocess.run([sys.executable, str(VERIFY_OTA), str(pkg3), str(k1_named)], stdout=subprocess.DEVNULL).returncode
            self.assertNotEqual(rc, 0)

            # Tampered image byte -> verify_ota rejects
            bad = bytearray(pkg2.read_bytes())
            bad[200] ^= 0x01
            bad_p = td / "bad.espota"
            bad_p.write_bytes(bad)
            rc_bad = subprocess.run([sys.executable, str(VERIFY_OTA), str(bad_p), str(k1_named)], stdout=subprocess.DEVNULL).returncode
            self.assertNotEqual(rc_bad, 0)


if __name__ == "__main__":
    unittest.main()
