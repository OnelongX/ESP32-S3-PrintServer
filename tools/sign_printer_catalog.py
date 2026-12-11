#!/usr/bin/env python3
"""Build and sign an OPC1 printer catalog for oneprint.cloud.

The firmware (src/cloud_control.c) downloads `/catalog/v1/printer/<sha256>.bin`,
verifies SHA-256 and an ECDSA P-256 signature over the body, then uses the
table to pick a driver for a printer identity.

Entry syntax (repeatable):
    --entry '04a9:176d:canon-mg2500::MG2500 series:'
    --entry '04e8:3297:samsung-ml191x-252x:Samsung::SPL'
    --entry '0:0:generic-ps:Acme:Laser 9:'
    vid:pid:id:mfg:mdl:cmd

Empty vid/pid = match by model name only (mdl required). Empty mfg/mdl/cmd
match anything. Only issuer tooling is here; there is no network access.
"""
import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

MAGIC = b"OPC1"
HEADER = 16
SIG = 64
MAX_ENTRIES = 128
MAX_ID = 40
MAX_FIELD = 40


class EntryError(ValueError):
    pass


def parse_entry(text):
    parts = text.split(":")
    if len(parts) != 6:
        raise EntryError(f"{text!r}: expected vid:pid:id:mfg:mdl:cmd")
    vid, pid, ident, mfg, mdl, cmd = parts
    try:
        vid, pid = int(vid, 16), int(pid, 16)
    except ValueError:
        raise EntryError(f"{text!r}: vid/pid must be hex") from None
    if not 0 <= vid <= 0xFFFF or not 0 <= pid <= 0xFFFF:
        raise EntryError(f"{text!r}: vid/pid out of range")
    if not 1 <= len(ident.encode()) <= MAX_ID:
        raise EntryError(f"{text!r}: driver id must be 1..{MAX_ID} bytes")
    for name, value in (("mfg", mfg), ("mdl", mdl), ("cmd", cmd)):
        if len(value.encode()) > MAX_FIELD:
            raise EntryError(f"{text!r}: {name} must be <= {MAX_FIELD} bytes")
    if not vid and not pid and not mdl:
        raise EntryError(f"{text!r}: a model-only entry needs a model")
    return {
        "vid": vid, "pid": pid, "id": ident.encode(),
        "mfg": mfg.encode(), "mdl": mdl.encode(), "cmd": cmd.encode(),
    }


def build(entries, version):
    if not 1 <= version <= 0xFFFFFFFF:
        raise EntryError("version must be 1..0xffffffff")
    if not 1 <= len(entries) <= MAX_ENTRIES:
        raise EntryError(f"1..{MAX_ENTRIES} entries")
    body = bytearray(HEADER)
    body[0:4] = MAGIC
    body[4:8] = struct.pack("<I", version)
    body[8:12] = struct.pack("<I", len(entries))
    for e in entries:
        body += struct.pack("<HHBBBB", e["vid"], e["pid"],
                            len(e["id"]), len(e["mfg"]), len(e["mdl"]), len(e["cmd"]))
        body += e["id"] + e["mfg"] + e["mdl"] + e["cmd"]
    body[12:16] = struct.pack("<I", len(body))
    return bytes(body)


def raw_signature(der):
    """DER-encoded ECDSA signature -> 64-byte r||s (P-256)."""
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


def sign(payload, key, openssl, check_anchor=True):
    spki = subprocess.check_output([openssl, "pkey", "-in", str(key), "-pubout", "-outform", "DER"])
    anchor = Path(__file__).resolve().parents[1] / "src" / "adapter_public_key.inc"
    if check_anchor and anchor.exists():
        expected = bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}\b", anchor.read_text()))
        if spki != bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200") + expected:
            raise EntryError("key does not match the adapter trust anchor")
    der = subprocess.check_output([openssl, "dgst", "-sha256", "-sign", str(key)], input=payload)
    return payload + raw_signature(der)


def self_test():
    entries = [
        parse_entry("04a9:176d:canon-mg2500::MG2500 series:"),
        parse_entry("04e8:3297:samsung-ml191x-252x:Samsung::SPL"),
        parse_entry("0:0:generic-ps:Acme:Laser 9:"),
    ]
    body = build(entries, 7)
    assert body[0:4] == MAGIC
    assert struct.unpack("<I", body[4:8])[0] == 7
    assert struct.unpack("<I", body[8:12])[0] == 3
    assert struct.unpack("<I", body[12:16])[0] == len(body)
    # Walk the entries the way the firmware parser does.
    at, seen = HEADER, []
    while at < len(body):
        vid, pid, il, ml, dl, cl = struct.unpack("<HHBBBB", body[at:at + 8])
        at += 8
        ident = body[at:at + il]; at += il
        at += ml + dl + cl
        seen.append((vid, pid, ident.decode()))
    assert seen == [(0x04A9, 0x176D, "canon-mg2500"),
                    (0x04E8, 0x3297, "samsung-ml191x-252x"),
                    (0, 0, "generic-ps")], seen
    for bad in ("04a9:176d", "04a9:176d:tools:" + "x" * 41 + "::", "0:0:generic-ps::::"):
        try:
            parse_entry(bad)
        except EntryError:
            pass
        else:
            raise AssertionError(f"accepted {bad!r}")
    print("sign_printer_catalog: self-test passed")


def main():
    p = argparse.ArgumentParser(description="Build and sign an OPC1 printer catalog.")
    p.add_argument("--entry", action="append", default=[],
                   help="vid:pid:driver-id:mfg:mdl:cmd (repeatable)")
    p.add_argument("--version", type=int)
    p.add_argument("--key", type=Path, help="P-256 private key (PEM)")
    p.add_argument("--openssl", default="openssl")
    p.add_argument("--payload", help="sign an existing OPC1 payload (hex) from the admin composer")
    p.add_argument("--out", type=Path)
    p.add_argument("--skip-anchor-check", action="store_true", help="testing only")
    p.add_argument("--self-test", action="store_true")
    a = p.parse_args()

    if a.self_test:
        self_test()
        return 0
    if a.payload:
        if not a.key:
            p.error("--key is required with --payload")
        try:
            payload = bytes.fromhex(a.payload)
        except ValueError:
            p.error("--payload must be hex")
        if (len(payload) < HEADER or payload[0:4] != MAGIC
                or struct.unpack("<I", payload[8:12])[0] > MAX_ENTRIES
                or struct.unpack("<I", payload[12:16])[0] != len(payload)):
            p.error("--payload is not a well-formed OPC1 body")
        blob = sign(payload, a.key, a.openssl, not a.skip_anchor_check)
        if a.out:
            a.out.write_bytes(blob)
            print(f"wrote {a.out} ({len(blob)} bytes, version {struct.unpack('<I', payload[4:8])[0]})")
        else:
            print(blob.hex())
        return 0
    if not a.entry or a.version is None or not a.key or not a.out:
        p.error("--entry, --version, --key and --out are required (or --self-test)")

    entries = [parse_entry(e) for e in a.entry]
    payload = build(entries, a.version)
    blob = sign(payload, a.key, a.openssl, not a.skip_anchor_check)
    a.out.write_bytes(blob)
    print(f"wrote {a.out} ({len(blob)} bytes, version {a.version}, {len(entries)} entries)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
