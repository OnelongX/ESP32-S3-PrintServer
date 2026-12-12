#!/usr/bin/env python3
"""Review and simulate the HP GDI/ZjStream path used by the HP 1018/1020 driver.

The harness parses a raw ZjStream capture (the bytes a Windows GDI driver sends
to a host-based HP LaserJet), checks the PJL/ZjStream framing and page fields,
and can decode every JBIG page with jbgtopbm to compare it with another capture.

It does not need a C compiler, a printer or QEMU. Decoding is optional; without
--jbgtopbm it still validates the framing and page metadata.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import zjstream_inspect

UEL = b"\x1b%-12345X"
PAPERS = {9: ("A4", 4961, 7016), 1: ("Letter", 5100, 6600)}
KNOWN_OPTIONS = {0x48, 0x5C}


class GdiError(Exception):
    pass


def _chunk(kind: int, items: int, reserved: int, payload: bytes = b"") -> bytes:
    return struct.pack(">IIIHH", 16 + len(payload), kind, items, reserved, 0x5A5A) + payload


def _item(key: int, value: int) -> bytes:
    return struct.pack(">IHBBI", 12, key, 1, 0, value)


def synthetic_capture(paper: int = 9, dpi: int = 600) -> bytes:
    """Small valid ZjStream used by the offline tests (not a printable page)."""
    name, video_x, video_y = PAPERS[paper]
    raster_x = (video_x + 31) // 32 * 32 if paper == 1 else (video_x + 31) // 32 * 32
    if paper == 9:
        raster_x = 4992
    else:
        raster_x = 5120
    page = b"".join(_item(key, value) for key, value in (
        (23, 0), (17, video_x), (18, video_y), (16, 1), (12, raster_x),
        (13, video_y), (7, 1), (8, dpi), (9, dpi), (5, 7), (4, 1),
        (3, paper), (6, 1),
    ))
    bih = struct.pack(">BBBBIIIBBBB", 0, 0, 1, 0, raster_x, video_y, 128, 0, 0, 3, 0x48)
    out = bytearray(UEL + b"@PJL JOB\n\x00" + UEL + b"JZJZ")
    out += _chunk(0, 3, 0x24, b"\0" * 36)
    out += _chunk(2, 13, 0x9C, page)
    out += _chunk(4, 0, 0, bih)
    out += _chunk(5, 0, 0, b"\0" * 8)
    out += _chunk(6, 0, 0)
    out += _chunk(3, 0, 0)
    out += _chunk(1, 0, 0)
    out += UEL + b"@PJL EOJ\n" + UEL
    return bytes(out)


def _decode_pbm(raw: bytes) -> tuple[int, int, bytes]:
    match = re.match(rb"P4\s+(\d+)\s+(\d+)\s", raw)
    if not match:
        raise GdiError("jbgtopbm output is not a binary PBM")
    width, height = int(match.group(1)), int(match.group(2))
    pixels = raw[match.end():]
    stride = (width + 7) // 8
    if len(pixels) < stride * height:
        raise GdiError("truncated PBM")
    return width, height, pixels[:stride * height]


def decode_pages(jbig_pages: list[bytes], tool: Path, work: Path) -> list[tuple[int, int, bytes]]:
    pages = []
    for number, payload in enumerate(jbig_pages, 1):
        source = work / f"page-{number}.jbg"
        target = work / f"page-{number}.pbm"
        source.write_bytes(payload)
        try:
            subprocess.run([str(tool), str(source), str(target)], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        except (OSError, subprocess.CalledProcessError) as exc:
            raise GdiError(f"jbgtopbm page {number} failed: {exc}") from exc
        pages.append(_decode_pbm(target.read_bytes()))
    return pages


def inspect_capture(data: bytes) -> tuple[dict, list[bytes]]:
    jbig_pages: list[bytes] = []
    try:
        report = zjstream_inspect.inspect(data, on_jbig=jbig_pages.append)
    except (ValueError, struct.error) as exc:
        raise GdiError(str(exc)) from exc
    return report, jbig_pages


def validate(data: bytes, report: dict) -> dict:
    if report.get("magic") != "JZJZ":
        raise GdiError(f"expected big-endian HP ZjStream JZJZ, got {report.get('magic')}")
    pages = report.get("pages", [])
    if not pages:
        raise GdiError("no pages")
    if report.get("other_records"):
        raise GdiError(f"unknown records: {report['other_records']}")
    prefix = data[:report.get("prefix_bytes", 0)]
    if b"@PJL JOB" not in prefix:
        raise GdiError("PJL JOB is missing before JZJZ")
    suffix_bytes = report.get("suffix_bytes", 0)
    suffix = data[-suffix_bytes:] if suffix_bytes else b""
    if b"@PJL EOJ" not in suffix:
        raise GdiError("PJL EOJ is missing after END_DOC")

    summary = []
    for number, page in enumerate(pages, 1):
        fields = page.get("fields", {})
        paper = fields.get("paper")
        if paper not in PAPERS:
            raise GdiError(f"page {number}: unsupported DMPAPER {paper}")
        name, video_x, video_y = PAPERS[paper]
        required = {
            "dpi_x": 600, "dpi_y": 600, "video_bpp": 1, "planes": 1,
            "video_x": video_x, "video_y": video_y, "raster_y": video_y,
            "copies": 1, "source": 7, "media": 1, "economode": 0,
        }
        for key, expected in required.items():
            got = fields.get(key)
            if key == "economode" and got is None:
                # The Pro family (P1102/M1132) omits ZJI_ECONOMODE; absent means the
                # printer default (off), so only a wrong present value is rejected.
                continue
            if got != expected:
                raise GdiError(f"page {number}: {key}={got!r}, expected {expected!r}")
        allowed_raster = (video_x, (video_x + 31) // 32 * 32)
        if paper == 1:
            allowed_raster = (5100, 5120)
        if fields.get("raster_x") not in allowed_raster:
            raise GdiError(f"page {number}: raster_x {fields.get('raster_x')} not in {allowed_raster}")
        blocks = page.get("jbig", [])
        if len(blocks) != 1:
            raise GdiError(f"page {number}: {len(blocks)} JBIG blocks, expected 1")
        block = blocks[0]
        # foo2zjs/Windows GDI may report the native raster_x (4961/5100) while
        # the JBIG BIH is padded to a 128-pixel stripe (4992/5120). OnePrint
        # reports the padded value in both places; accept either pairing.
        expected_bih = {fields["raster_x"], (fields["raster_x"] + 127) // 128 * 128}
        if block["width"] not in expected_bih or block["height"] != fields["raster_y"]:
            raise GdiError(f"page {number}: BIH size does not match page fields")
        if block["stripe_height"] != 128 or block["planes"] != 1:
            raise GdiError(f"page {number}: unsupported JBIG geometry")
        if block["layers"] != [0, 0] or block["mx"] or block["my"]:
            raise GdiError(f"page {number}: unsupported JBIG layers/mx/my")
        if int(block["options"], 16) not in KNOWN_OPTIONS:
            raise GdiError(f"page {number}: unknown JBIG options {block['options']}")
        if not block["bid_records"] or not block["bid_bytes"]:
            raise GdiError(f"page {number}: no JBIG BID data")
        summary.append({
            "page": number, "paper": name, "dpi": fields["dpi_x"],
            "video": [fields["video_x"], fields["video_y"]],
            "raster": [fields["raster_x"], fields["raster_y"]],
            "options": block["options"], "bid_bytes": block["bid_bytes"],
        })
    return {"pages": summary, "prefix_bytes": report.get("prefix_bytes", 0),
            "suffix_bytes": suffix_bytes, "sha256": hashlib.sha256(data).hexdigest()}


def compare(capture: Path, reference: Path, tool: Path | None) -> dict:
    first, first_jbig = inspect_capture(capture.read_bytes())
    second, second_jbig = inspect_capture(reference.read_bytes())
    out = {"capture": capture.name, "reference": reference.name,
           "capture_sha256": hashlib.sha256(capture.read_bytes()).hexdigest(),
           "reference_sha256": hashlib.sha256(reference.read_bytes()).hexdigest()}
    if len(first_jbig) != len(second_jbig):
        raise GdiError(f"page count differs: {len(first_jbig)} vs {len(second_jbig)}")
    if tool is None:
        out["decoded"] = False
        out["note"] = "metadata only; pass --jbgtopbm to compare pixels"
        return out
    with tempfile.TemporaryDirectory(prefix="gdi-zjs-") as temp:
        work = Path(temp)
        first_dir = work / "a"
        second_dir = work / "b"
        first_dir.mkdir()
        second_dir.mkdir()
        a = decode_pages(first_jbig, tool, first_dir)
        b = decode_pages(second_jbig, tool, second_dir)
    if len(a) != len(b):
        raise GdiError("decoded page count differs")
    out["decoded"] = True
    out["pages"] = []
    for number, (left, right) in enumerate(zip(a, b), 1):
        if left[:2] != right[:2]:
            raise GdiError(f"page {number}: decoded size differs {left[:2]} vs {right[:2]}")
        width, height, lp = left
        right_pixels = right[2]
        diff = sum((x ^ y).bit_count() for x, y in zip(lp, right_pixels))
        out["pages"].append({"page": number, "width": width, "height": height,
                             "pixel_differences": diff})
        if diff:
            raise GdiError(f"page {number}: {diff} pixel differences")
    return out


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Validate/simulate HP GDI ZjStream output")
    parser.add_argument("capture", type=Path)
    parser.add_argument("--reference", type=Path, help="second ZjStream capture (e.g. foo2zjs GDI reference)")
    parser.add_argument("--jbgtopbm", type=Path, help="path to jbgtopbm for pixel comparison")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)
    try:
        data = args.capture.read_bytes()
        report, _ = inspect_capture(data)
        summary = validate(data, report)
        out = {"ok": True, "capture": summary}
        if args.reference:
            out["compare"] = compare(args.capture, args.reference, args.jbgtopbm)
        if args.json:
            print(json.dumps(out, indent=2))
        else:
            print(f"PASS {args.capture.name}: {len(summary['pages'])} page(s), "
                  f"{summary['prefix_bytes']} prefix bytes, sha256 {summary['sha256'][:16]}")
            for page in summary["pages"]:
                print(f"      page {page['page']}: {page['paper']} {page['dpi']} dpi, "
                      f"video={page['video']}, raster={page['raster']}, "
                      f"options={page['options']}, BID={page['bid_bytes']} bytes")
            if args.reference:
                comp = out["compare"]
                if comp["decoded"]:
                    print(f"      compared with {comp['reference']}: "
                          f"{len(comp['pages'])} page(s), pixel differences 0")
                else:
                    print(f"      metadata compared with {comp['reference']} (no decoder)")
        return 0
    except (GdiError, OSError) as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc)}))
        else:
            print(f"FAIL {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
