#!/usr/bin/env python3
"""Compile, inspect, and sign OPD1 driver & enhanced matching packs for OnePrint.

The firmware (components/printers/driver_pack.c + src/cloud_control.c) verifies
SHA-256 and a trailing 64-byte ECDSA P-256 (r||s) signature over the OPD1 body,
persists the blob to NVS ("drvpack" <= 4096 B or "opd_dev" <= 2048 B), and
instantiates parameterized local printer_driver_t entries + matching rules.

Examples:
    python tools/sign_driver_pack.py --spec docs/driver-packs/fleet-v1.json \
        --key adapter.pem --out fleet-v1.opd1.bin
    python tools/sign_driver_pack.py --spec docs/driver-packs/fleet-v1.json \
        --compose-unsigned fleet-v1.unsigned.bin
    python tools/sign_driver_pack.py --inspect fleet-v1.opd1.bin
    python tools/sign_driver_pack.py --self-test
"""
import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

MAGIC = b"OPD1"
HEADER_SIZE = 16
SIG_SIZE = 64
MAX_BLOB_SIZE = 4096
MAX_DEV_BLOB_SIZE = 2048
MAX_DRIVERS = 12
MAX_RULES = 96

ENGINES = {
    "alias": 0,
    "hbp_delta": 1,
    "hbp_jbig1": 2,
    "escp2": 3,
    "qpdl": 4,
    "gdi_jbig": 5,
    "zjstream": 6,
    "pantum_pl": 7,
}
ENGINE_NAMES = {v: k for k, v in ENGINES.items()}

PAPERS = {
    "A4": 0x01,
    "Letter": 0x02,
    "A5": 0x04,
    "B5": 0x08,
    "4x6": 0x10,
}

GDI_FRAMINGS = {
    "ddst": 0,
    "hbpl2": 1,
    "clj": 2,
    "lava": 3,
    "opl": 4,
}

RULE_FLAGS = {
    "override_builtin": 0x0001,
    "mdl_substr": 0x0002,
    "mdl_prefix": 0x0004,
    "has_identity": 0x0008,
    "allow_empty_cmd": 0x0010,
    "hp_mfg_alias": 0x0020,
}

ID_RE = re.compile(r"^[a-z0-9_-]{1,31}$")


class PackError(ValueError):
    pass


def parse_u16_hex_or_int(val, name):
    if val is None or val == "":
        return 0
    if isinstance(val, int):
        v = val
    elif isinstance(val, str):
        v = int(val, 16) if val.lower().startswith("0x") or re.fullmatch(r"[0-9a-fA-F]{4}", val) else int(val, 0)
    else:
        raise PackError(f"{name}: invalid integer {val!r}")
    if not 0 <= v <= 0xFFFF:
        raise PackError(f"{name}: out of uint16 range ({v})")
    return v


def encode_wire_str(text, min_len, max_len, name, is_id=False):
    if text is None:
        text = ""
    if not isinstance(text, str):
        raise PackError(f"{name}: expected string")
    raw = text.encode("ascii")
    if not min_len <= len(raw) <= max_len:
        raise PackError(f"{name}: length {len(raw)} not in {min_len}..{max_len}")
    for b in raw:
        if b < 0x20 or b > 0x7E or b in (ord('"'), ord("\\")):
            raise PackError(f"{name}: disallowed byte 0x{b:02x} in {text!r}")
    if is_id and not ID_RE.match(text):
        raise PackError(f"{name}: invalid id {text!r} (expected [a-z0-9_-]{{1,31}})")
    return bytes([len(raw)]) + raw + b"\x00"


def encode_driver(drv, seen_ids):
    did = drv.get("id", "")
    if did == "none" or did in seen_ids:
        raise PackError(f"driver id {did!r} is reserved or duplicated")
    seen_ids.add(did)

    eng_name = drv.get("engine", "")
    if eng_name not in ENGINES:
        raise PackError(f"driver {did}: unknown engine {eng_name!r}")
    eng = ENGINES[eng_name]

    drv_flags = 0
    if drv.get("color", False):
        drv_flags |= 0x01
    duplex = drv.get("duplex", "none")
    if duplex == "normal":
        drv_flags |= 0x02
    elif duplex == "rotated":
        drv_flags |= 0x04
    elif duplex != "none":
        raise PackError(f"driver {did}: invalid duplex {duplex!r}")
    if drv.get("landscape_raster", False):
        drv_flags |= 0x08
    if drv.get("usb_ipp", False):
        if eng != ENGINES["alias"]:
            raise PackError(f"driver {did}: usb_ipp only allowed on alias engine")
        drv_flags |= 0x10
    if drv.get("scanner", False):
        drv_flags |= 0x20

    paper_mask = 0
    for p in drv.get("papers", ["A4", "Letter"]):
        if p not in PAPERS:
            raise PackError(f"driver {did}: unknown paper {p!r}")
        paper_mask |= PAPERS[p]
    if not paper_mask:
        raise PackError(f"driver {did}: empty papers")

    res = drv.get("resolutions", [])
    if not 1 <= len(res) <= 4:
        raise PackError(f"driver {did}: resolutions must have 1..4 entries")
    for i, r in enumerate(res):
        if not isinstance(r, int) or not 100 <= r <= 2400:
            raise PackError(f"driver {did}: invalid resolution {r!r}")
        if i > 0 and r <= res[i - 1]:
            raise PackError(f"driver {did}: resolutions must be strictly ascending")

    margins = drv.get("margins", [0, 0, 0, 0])
    if len(margins) != 4 or any(not isinstance(m, int) or not 0 <= m <= 2500 for m in margins):
        raise PackError(f"driver {did}: margins must be 4 ints in 0..2500 (1/100 mm)")

    params_obj = drv.get("params", {})
    if eng == ENGINES["alias"]:
        base_id = params_obj.get("base_id", "")
        target_dpi = int(params_obj.get("target_dpi", 0))
        x_shift = int(params_obj.get("default_x_shift_hmm", 0))
        if not -1000 <= x_shift <= 1000:
            raise PackError(f"driver {did}: default_x_shift_hmm out of range")
        params = encode_wire_str(base_id, 1, 31, f"{did}.base_id", is_id=True) + struct.pack("<Hh", target_dpi, x_shift)
    elif eng == ENGINES["hbp_delta"]:
        if paper_mask != (PAPERS["A4"] | PAPERS["Letter"]):
            raise PackError(f"driver {did}: hbp_delta requires papers=['A4','Letter']")
        wake = int(params_obj.get("wake", 0))
        pjl_paper = 1 if params_obj.get("pjl_paper", False) else 0
        left = int(params_obj.get("left", 96))
        w = params_obj.get("width", [4776, 4912])
        h = params_obj.get("height", [6816, 6400])
        if not 0 <= wake <= 128 or not 0 <= left <= 1024 or len(w) != 2 or len(h) != 2:
            raise PackError(f"driver {did}: invalid hbp_delta params")
        params = struct.pack("<BBHHHHH", wake, pjl_paper, left, w[0], w[1], h[0], h[1])
    elif eng == ENGINES["hbp_jbig1"]:
        if paper_mask != (PAPERS["A4"] | PAPERS["Letter"]):
            raise PackError(f"driver {did}: hbp_jbig1 requires papers=['A4','Letter']")
        wake = int(params_obj.get("wake", 64))
        enter_hbp = 1 if params_obj.get("enter_hbp", True) else 0
        pjl_duplex = 1 if params_obj.get("pjl_duplex", True) else 0
        l0 = int(params_obj.get("l0", 128))
        left_600 = int(params_obj.get("left_600", 96))
        top_600 = int(params_obj.get("top_600", 100))
        w = params_obj.get("w_600", [4776, 4912])
        h = params_obj.get("h_600", [6816, 6400])
        if not 0 <= wake <= 256 or not 16 <= l0 <= 512 or len(w) != 2 or len(h) != 2:
            raise PackError(f"driver {did}: invalid hbp_jbig1 params")
        params = struct.pack("<HBBHHHHHHH", wake, enter_hbp, pjl_duplex, l0,
                             left_600, top_600, w[0], w[1], h[0], h[1])
    elif eng == ENGINES["escp2"]:
        channels = int(params_obj.get("channels", 4))
        if channels not in (1, 4, 6):
            raise PackError(f"driver {did}: escp2 channels must be 1, 4, or 6")
        microweave = 1 if params_obj.get("microweave", True) else 0
        dot_size = int(params_obj.get("dot_size", 0))
        esc_k_mode = int(params_obj.get("esc_k_mode", 0))
        d4_exit = 1 if params_obj.get("d4_exit", True) else 0
        margin_hmm = int(params_obj.get("margin_hmm", 300))
        params = struct.pack("<BBBBBH", channels, microweave, dot_size, esc_k_mode, d4_exit, margin_hmm)
    elif eng == ENGINES["qpdl"]:
        if paper_mask != (PAPERS["A4"] | PAPERS["Letter"]):
            raise PackError(f"driver {did}: qpdl requires papers=['A4','Letter']")
        ver = int(params_obj.get("version", 3))
        planes = int(params_obj.get("planes", 1))
        comp = int(params_obj.get("comp", 0x11))
        left = int(params_obj.get("left", 96))
        top = int(params_obj.get("top", 125))
        b = params_obj.get("bytes", [620, 638])
        if comp not in (0x11, 0x0D, 0x15) or len(b) != 2:
            raise PackError(f"driver {did}: invalid qpdl params")
        params = struct.pack("<BBBBBHH", ver, planes, comp, left, top, b[0], b[1])
    elif eng == ENGINES["gdi_jbig"]:
        if paper_mask != (PAPERS["A4"] | PAPERS["Letter"]) or res != [600]:
            raise PackError(f"driver {did}: gdi_jbig requires A4+Letter and resolutions=[600]")
        f_val = params_obj.get("framing", "ddst")
        framing = GDI_FRAMINGS[f_val] if isinstance(f_val, str) else int(f_val)
        left = int(params_obj.get("left", 0))
        top = int(params_obj.get("top", 0))
        params = struct.pack("<BBB", framing, left, top)
    elif eng == ENGINES["zjstream"]:
        if paper_mask & ~0x0F:
            raise PackError(f"driver {did}: zjstream only supports A4/Letter/A5/B5")
        pro = 1 if params_obj.get("pro", False) else 0
        allow_hd = 1 if params_obj.get("allow_hd", False) else 0
        hd_clip = int(params_obj.get("hd_clip", 96))
        l0 = int(params_obj.get("l0", 128))
        if not 0 <= hd_clip <= 512 or not 16 <= l0 <= 512:
            raise PackError(f"driver {did}: invalid zjstream hd_clip/l0")
        for r in res:
            if r not in (300, 600, 1200) or (r == 1200 and not allow_hd):
                raise PackError(f"driver {did}: invalid zjstream resolution {r}")
        params = struct.pack("<BBHH", pro, allow_hd, hd_clip, l0)
    elif eng == ENGINES["pantum_pl"]:
        if paper_mask != (PAPERS["A4"] | PAPERS["Letter"]):
            raise PackError(f"driver {did}: pantum_pl requires papers=['A4','Letter']")
        if any(r not in (300, 600) for r in res):
            raise PackError(f"driver {did}: pantum_pl only supports 300/600 dpi")
        density = int(params_obj.get("density", 2))
        left = params_obj.get("left", [112, 118])
        top = params_obj.get("top", [118, 118])
        w = params_obj.get("width", [4736, 4864])
        h = params_obj.get("height", [6780, 6364])
        if (not 1 <= density <= 5 or len(left) != 2 or len(top) != 2 or len(w) != 2 or len(h) != 2 or
            any(not 0 <= x <= 1024 for x in left + top) or
            any(not 64 <= x <= 5120 or (x & 7) != 0 for x in w) or
            any(not 64 <= x <= 8192 for x in h)):
            raise PackError(f"driver {did}: invalid pantum_pl params")
        params = struct.pack("<BHHHHHHHH", density, left[0], left[1], top[0], top[1], w[0], w[1], h[0], h[1])
    else:
        raise PackError(f"driver {did}: unhandled engine {eng}")

    if len(params) > 255:
        raise PackError(f"driver {did}: params too long")

    vid = parse_u16_hex_or_int(drv.get("usb_vid", 0), f"{did}.usb_vid")
    pid = parse_u16_hex_or_int(drv.get("usb_pid", 0), f"{did}.usb_pid")

    out = bytearray()
    out += encode_wire_str(did, 1, 31, f"{did}.id", is_id=True)
    out += encode_wire_str(drv.get("make_model", ""), 1, 63, f"{did}.make_model")
    out += encode_wire_str(drv.get("usb_mfg", ""), 1, 31, f"{did}.usb_mfg")
    out += encode_wire_str(drv.get("usb_mdl", ""), 1, 47, f"{did}.usb_mdl")
    out += struct.pack("<HHBBBB", vid, pid, eng, drv_flags, paper_mask, len(res))
    for r in res:
        out += struct.pack("<H", r)
    out += struct.pack("<HHHHB", margins[0], margins[1], margins[2], margins[3], len(params))
    out += params
    return bytes(out)


def encode_rule(rule):
    vid = parse_u16_hex_or_int(rule.get("vid", 0), "rule.vid")
    pid = parse_u16_hex_or_int(rule.get("pid", 0), "rule.pid")
    flags = 0
    for f in rule.get("flags", []):
        if f not in RULE_FLAGS:
            raise PackError(f"rule: unknown flag {f!r}")
        flags |= RULE_FLAGS[f]
    if (flags & RULE_FLAGS["mdl_substr"]) and (flags & RULE_FLAGS["mdl_prefix"]):
        raise PackError("rule: mdl_substr and mdl_prefix are mutually exclusive")

    ident_hex = rule.get("identity_sha256", "")
    ident_bytes = b""
    if ident_hex:
        ident_bytes = bytes.fromhex(ident_hex)
        if len(ident_bytes) != 32:
            raise PackError("rule: identity_sha256 must be 64 hex chars")
        flags |= RULE_FLAGS["has_identity"]
    elif flags & RULE_FLAGS["has_identity"]:
        raise PackError("rule: has_identity flag requires identity_sha256")

    mdl = rule.get("mdl", "")
    if not vid and not mdl and not ident_bytes:
        raise PackError("rule: must specify vid, mdl, or identity_sha256")

    out = bytearray()
    out += struct.pack("<HHH", vid, pid, flags)
    out += encode_wire_str(rule.get("target", ""), 1, 31, "rule.target", is_id=True)
    out += encode_wire_str(rule.get("mfg", ""), 0, 47, "rule.mfg")
    out += encode_wire_str(mdl, 0, 63, "rule.mdl")
    out += encode_wire_str(rule.get("cmd_all", ""), 0, 63, "rule.cmd_all")
    out += encode_wire_str(rule.get("cmd_any", ""), 0, 63, "rule.cmd_any")
    out += encode_wire_str(rule.get("cmd_none", ""), 0, 63, "rule.cmd_none")
    out += ident_bytes
    return bytes(out)


def compile_spec(spec, max_blob=MAX_BLOB_SIZE):
    version = int(spec.get("version", 0))
    if not 1 <= version <= 0xFFFFFFFF:
        raise PackError("version must be 1..0xffffffff")
    drivers = spec.get("drivers", [])
    rules = spec.get("rules", [])
    if len(drivers) > MAX_DRIVERS:
        raise PackError(f"at most {MAX_DRIVERS} drivers")
    if len(rules) > MAX_RULES:
        raise PackError(f"at most {MAX_RULES} rules")
    if not drivers and not rules:
        raise PackError("pack must define at least one driver or rule")

    body = bytearray(HEADER_SIZE)
    body[0:4] = MAGIC
    body[4:8] = struct.pack("<I", version)
    body[8] = len(drivers)
    body[9] = len(rules)
    body[10:12] = struct.pack("<H", 0)

    seen_ids = set()
    for d in drivers:
        body += encode_driver(d, seen_ids)
    for r in rules:
        body += encode_rule(r)

    body[12:16] = struct.pack("<I", len(body))
    if len(body) + SIG_SIZE > max_blob:
        raise PackError(f"pack size {len(body) + SIG_SIZE} exceeds budget {max_blob} bytes")
    return bytes(body)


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


def load_anchor_bytes():
    anchor = Path(__file__).resolve().parents[1] / "src" / "adapter_public_key.inc"
    if not anchor.exists():
        return None
    return bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}\b", anchor.read_text()))


def sign_body(body, key_path, openssl="openssl", check_anchor=True):
    expected_pub = load_anchor_bytes() if check_anchor else None
    try:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

        priv = serialization.load_pem_private_key(Path(key_path).read_bytes(), password=None)
        if expected_pub is not None:
            raw_pub = priv.public_key().public_bytes(
                serialization.Encoding.X962,
                serialization.PublicFormat.UncompressedPoint,
            )
            if raw_pub != expected_pub:
                raise PackError("key does not match src/adapter_public_key.inc trust anchor")
        der = priv.sign(body, ec.ECDSA(hashes.SHA256()))
        r, s = decode_dss_signature(der)
        return body + r.to_bytes(32, "big") + s.to_bytes(32, "big")
    except ImportError:
        pass

    spki = subprocess.check_output([openssl, "pkey", "-in", str(key_path), "-pubout", "-outform", "DER"])
    if expected_pub is not None:
        if spki != bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200") + expected_pub:
            raise PackError("key does not match src/adapter_public_key.inc trust anchor")
    der = subprocess.check_output([openssl, "dgst", "-sha256", "-sign", str(key_path)], input=body)
    return body + raw_signature_from_der(der)


def inspect_blob(blob):
    if len(blob) < HEADER_SIZE + SIG_SIZE or blob[0:4] != MAGIC:
        raise PackError("not a valid OPD1 blob")
    version, dcnt, rcnt, flags, body_len = struct.unpack("<IBBHI", blob[4:16])
    if body_len + SIG_SIZE != len(blob):
        raise PackError(f"body_len mismatch: header={body_len}, actual={len(blob) - SIG_SIZE}")

    def rd_str(pos):
        slen = blob[pos]
        pos += 1
        s = blob[pos:pos + slen].decode("ascii")
        assert blob[pos + slen] == 0
        return s, pos + slen + 1

    pos = HEADER_SIZE
    drivers = []
    for _ in range(dcnt):
        did, pos = rd_str(pos)
        mm, pos = rd_str(pos)
        mfg, pos = rd_str(pos)
        mdl, pos = rd_str(pos)
        vid, pid, eng, dflags, pmask, nres = struct.unpack("<HHBBBB", blob[pos:pos + 8])
        pos += 8
        res = list(struct.unpack(f"<{nres}H", blob[pos:pos + 2 * nres]))
        pos += 2 * nres
        ml, mr, mt, mb, plen = struct.unpack("<HHHHB", blob[pos:pos + 9])
        pos += 9 + plen
        drivers.append({
            "id": did, "make_model": mm, "engine": ENGINE_NAMES.get(eng, eng),
            "vid": f"{vid:04x}", "pid": f"{pid:04x}", "resolutions": res,
            "scanner": bool(dflags & 0x20),
        })

    rules = []
    for _ in range(rcnt):
        vid, pid, rflags = struct.unpack("<HHH", blob[pos:pos + 6])
        pos += 6
        target, pos = rd_str(pos)
        mfg, pos = rd_str(pos)
        mdl, pos = rd_str(pos)
        c_all, pos = rd_str(pos)
        c_any, pos = rd_str(pos)
        c_none, pos = rd_str(pos)
        if rflags & RULE_FLAGS["has_identity"]:
            pos += 32
        rules.append({
            "vid": f"{vid:04x}", "pid": f"{pid:04x}", "flags": f"0x{rflags:04x}",
            "target": target, "mfg": mfg, "mdl": mdl,
            "cmd_all": c_all, "cmd_any": c_any, "cmd_none": c_none,
        })

    if pos != body_len:
        raise PackError(f"trailing unparsed bytes: pos={pos}, body_len={body_len}")
    return {
        "version": version,
        "size": len(blob),
        "body_len": body_len,
        "sha256": hashlib.sha256(blob).hexdigest(),
        "drivers": drivers,
        "rules": rules,
    }


def self_test():
    spec = {
        "version": 1,
        "drivers": [
            {
                "id": "opd-alias-300",
                "make_model": "Alias 300-to-600 Test",
                "usb_mfg": "RICOH",
                "usb_mdl": "SP 112",
                "engine": "alias",
                "papers": ["A4", "Letter"],
                "resolutions": [300, 600],
                "margins": [423, 423, 423, 423],
                "params": {"base_id": "ricoh-ddst", "target_dpi": 600, "default_x_shift_hmm": 50},
            },
            {
                "id": "opd-lenovo-delta",
                "make_model": "Lenovo M7605D HBP",
                "usb_mfg": "Lenovo",
                "usb_mdl": "M7605D",
                "usb_vid": "0x17ef",
                "usb_pid": "0x561c",
                "engine": "hbp_delta",
                "duplex": "rotated",
                "papers": ["A4", "Letter"],
                "resolutions": [300, 600],
                "margins": [407, 377, 424, 424],
                "params": {"wake": 0, "pjl_paper": False, "left": 96, "width": [4776, 4912], "height": [6816, 6400]},
            },
            {
                "id": "opd-epson-l800-6c",
                "make_model": "EPSON L800 6-Color ESC/P2",
                "usb_mfg": "EPSON",
                "usb_mdl": "L800 Series",
                "usb_vid": "0x04b8",
                "usb_pid": "0x002a",
                "engine": "escp2",
                "color": True,
                "papers": ["A4", "Letter", "4x6"],
                "resolutions": [300, 360, 600, 720],
                "margins": [300, 300, 300, 300],
                "params": {"channels": 6, "microweave": True, "dot_size": 0, "esc_k_mode": 0, "d4_exit": True, "margin_hmm": 300},
            },
            {
                "id": "opd-hp-zj-hd",
                "make_model": "HP LaserJet Custom ZjStream",
                "usb_mfg": "Hewlett-Packard",
                "usb_mdl": "LaserJet Custom",
                "engine": "zjstream",
                "scanner": True,
                "papers": ["A4", "Letter", "A5", "B5"],
                "resolutions": [300, 600, 1200],
                "margins": [423, 423, 423, 423],
                "params": {"pro": False, "allow_hd": True, "hd_clip": 96, "l0": 128},
            },
            {
                "id": "opd-pantum-pl-custom",
                "make_model": "Pantum Custom PL",
                "usb_mfg": "Pantum",
                "usb_mdl": "P2506W",
                "engine": "pantum_pl",
                "papers": ["A4", "Letter"],
                "resolutions": [300, 600],
                "margins": [474, 474, 500, 500],
                "params": {"density": 3, "left": [112, 118], "top": [118, 118], "width": [4736, 4864], "height": [6780, 6364]},
            },
        ],
        "rules": [
            {
                "vid": "0x04b8", "pid": "0x002a",
                "flags": ["mdl_substr"],
                "target": "opd-epson-l800-6c",
                "mfg": "EPSON", "mdl": "L800",
                "cmd_any": "ESCPL2",
            },
            {
                "vid": "0x17ef", "pid": "0x561c",
                "flags": ["override_builtin", "mdl_prefix"],
                "target": "opd-lenovo-delta",
                "mfg": "Lenovo", "mdl": "M7605",
                "cmd_all": "PJL,HBP", "cmd_none": "PCLXL,PS",
            },
        ],
    }
    body = compile_spec(spec)
    unsigned_blob = body + (b"\x00" * SIG_SIZE)
    info = inspect_blob(unsigned_blob)
    assert info["version"] == 1
    assert len(info["drivers"]) == 5
    assert info["drivers"][3]["scanner"] is True
    assert len(info["rules"]) == 2

    # Negative validation checks
    for bad_spec in (
        {"version": 0, "drivers": [], "rules": spec["rules"]},
        {"version": 1, "drivers": [], "rules": []},
        {"version": 1, "drivers": [], "rules": [{"target": "generic-pcl5e"}]},
        {"version": 1, "drivers": [], "rules": [{"vid": "0x1234", "target": "generic-pcl5e", "flags": ["mdl_substr", "mdl_prefix"]}]},
    ):
        try:
            compile_spec(bad_spec)
        except PackError:
            pass
        else:
            raise AssertionError(f"accepted invalid spec: {bad_spec}")

    # Test real ECDSA signing when cryptography is installed.
    try:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature
        import tempfile

        priv = ec.generate_private_key(ec.SECP256R1())
        pem = priv.private_bytes(
            serialization.Encoding.PEM,
            serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        )
        with tempfile.TemporaryDirectory() as td:
            kp = Path(td) / "test.pem"
            kp.write_bytes(pem)
            signed = sign_body(body, kp, check_anchor=False)
            assert len(signed) == len(body) + SIG_SIZE
            r = int.from_bytes(signed[-64:-32], "big")
            s = int.from_bytes(signed[-32:], "big")
            priv.public_key().verify(encode_dss_signature(r, s), body, ec.ECDSA(hashes.SHA256()))
    except ImportError:
        pass

    print("sign_driver_pack: self-test passed")


def main():
    p = argparse.ArgumentParser(description="Compile, inspect, and sign OPD1 driver packs.")
    p.add_argument("--spec", type=Path, help="JSON driver pack specification")
    p.add_argument("--key", type=Path, help="ECDSA P-256 private key (PEM)")
    p.add_argument("--openssl", default="openssl")
    p.add_argument("--out", type=Path, help="Output signed OPD1 binary path")
    p.add_argument("--compose-unsigned", type=Path, help="Write unsigned body + 64 zero bytes (for offline signing/testing)")
    p.add_argument("--payload", help="Sign an existing OPD1 body (hex)")
    p.add_argument("--inspect", type=Path, help="Inspect an OPD1 binary file")
    p.add_argument("--scope", choices=("fleet", "device"), default="fleet")
    p.add_argument("--skip-anchor-check", action="store_true", help="testing only")
    p.add_argument("--self-test", action="store_true")
    a = p.parse_args()

    if a.self_test:
        self_test()
        return 0
    if a.inspect:
        info = inspect_blob(a.inspect.read_bytes())
        print(json.dumps(info, indent=2))
        return 0

    max_blob = MAX_DEV_BLOB_SIZE if a.scope == "device" else MAX_BLOB_SIZE

    if a.payload:
        if not a.key:
            p.error("--key is required with --payload")
        body = bytes.fromhex(a.payload)
        if len(body) < HEADER_SIZE or body[0:4] != MAGIC or struct.unpack("<I", body[12:16])[0] != len(body):
            p.error("--payload is not a well-formed OPD1 body")
        blob = sign_body(body, a.key, a.openssl, not a.skip_anchor_check)
        if a.out:
            a.out.write_bytes(blob)
            print(f"wrote {a.out} ({len(blob)} bytes, sha256={hashlib.sha256(blob).hexdigest()})")
        else:
            print(blob.hex())
        return 0

    if not a.spec:
        p.error("--spec, --payload, --inspect, or --self-test is required")

    spec = json.loads(a.spec.read_text(encoding="utf-8"))
    body = compile_spec(spec, max_blob=max_blob)
    if a.compose_unsigned:
        blob = body + (b"\x00" * SIG_SIZE)
        a.compose_unsigned.write_bytes(blob)
        print(f"wrote unsigned {a.compose_unsigned} ({len(blob)} bytes, body={len(body)})")
        return 0

    if not a.key or not a.out:
        p.error("--key and --out are required to sign --spec (or use --compose-unsigned)")
    blob = sign_body(body, a.key, a.openssl, not a.skip_anchor_check)
    a.out.write_bytes(blob)
    sha = hashlib.sha256(blob).hexdigest()
    ver = struct.unpack("<I", body[4:8])[0]
    print(f"wrote {a.out} ({len(blob)} bytes, version={ver}, sha256={sha})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
