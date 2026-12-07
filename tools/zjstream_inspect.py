#!/usr/bin/env python3
"""Inspect an offline ZjStream capture. Reports framing, not printer compatibility."""
import argparse
import json
import struct
from pathlib import Path

PAGE_FIELDS = dict(enumerate((
    "paper", "copies", "source", "media", "planes", "dpi_x", "dpi_y", "offset_x", "offset_y",
    "raster_x", "raster_y", "collate", "quantity", "video_bpp", "video_x", "video_y",
    "interlace", "plane", "palette", "ret", "economode",
), 3))
MAX_CAPTURE = 128 * 1024 * 1024


def page_fields(p, items, endian):
    fields = {}
    pos = 0
    for _ in range(items):
        if pos + 8 > len(p):
            raise ValueError("truncated page item header")
        size, key, kind, _ = struct.unpack_from(endian + "IHBB", p, pos)
        if size < 8 or pos + size > len(p):
            raise ValueError("invalid page item size")
        if kind == 1 and size == 12 and key in PAGE_FIELDS:
            fields[PAGE_FIELDS[key]] = struct.unpack_from(endian + "I", p, pos + 8)[0]
        pos += size
    return fields


def inspect(data, on_jbig=None):
    """Read metadata; optionally pass each completed BIH+BID to a caller."""
    # Look for a signature followed by a plausible START_DOC; PJL may contain
    # the same four letters in an unrelated string.
    for pos in range(min(len(data) - 19, 65536)):
        magic = data[pos:pos + 4]
        if magic not in (b"JZJZ", b"ZJZJ"):
            continue
        endian = ">" if magic == b"JZJZ" else "<"
        size, kind, _, _, sig = struct.unpack_from(endian + "IIIHH", data, pos + 4)
        if 16 <= size <= len(data) - pos - 4 and kind == 0 and sig == 0x5a5a:
            break
    else:
        raise ValueError("no ZjStream START_DOC found (not a raw ZjStream capture?)")
    report = {"magic": magic.decode("ascii"), "prefix_bytes": pos, "pages": [], "other_records": {}}
    page = None
    block = None
    image = None
    pos += 4
    while pos + 16 <= len(data):
        size, kind, items, reserved, sig = struct.unpack_from(endian + "IIIHH", data, pos)
        if sig != 0x5a5a or size < 16 or pos + size > len(data):
            raise ValueError(f"invalid or truncated record at byte {pos}")
        payload = memoryview(data)[pos + 16:pos + size]
        pos += size
        if kind == 0:
            if "doc_items" in report:
                raise ValueError("unexpected second START_DOC")
            report.update(doc_items=items, doc_reserved=reserved)
        elif kind == 1:
            if page is not None or not report["pages"]:
                raise ValueError("END_DOC without a complete page")
            report["suffix_bytes"] = len(data) - pos
            return report
        elif kind == 2:
            if page is not None:
                raise ValueError("START_PAGE before END_PAGE")
            page = {"fields": page_fields(payload, items, endian), "jbig": []}
        elif kind == 3:
            if page is None or block is not None:
                raise ValueError("END_PAGE outside a page or before END_JBIG")
            report["pages"].append(page)
            page = None
        elif kind == 4:
            if page is None or block is not None or len(payload) != 20:
                raise ValueError("unexpected JBIG header or invalid BIH length")
            # T.82 uses big endian even in a little-endian ZjStream.
            dl, d, planes, _, width, height, stripe, mx, my, order, options = struct.unpack(
                ">BBBBIIIBBBB", payload)
            image = bytearray(payload) if on_jbig else None
            block = dict(width=width, height=height, stripe_height=stripe, planes=planes,
                         layers=[dl, d], mx=mx, my=my, order=f"0x{order:02x}", options=f"0x{options:02x}",
                         bid_records=0, bid_bytes=0, last_bid_bytes=0, last_bid_zero_suffix=0)
        elif kind == 5:
            if block is None or not payload:
                raise ValueError("empty JBIG data or data outside BIH/END_JBIG")
            zeroes = 0
            for byte in reversed(payload):
                if byte:
                    break
                zeroes += 1
            if image is not None:
                image.extend(payload)
            block["bid_records"] += 1
            block["bid_bytes"] += len(payload)
            block["last_bid_bytes"] = len(payload)
            block["last_bid_zero_suffix"] = zeroes
        elif kind == 6:
            if block is None or not block["bid_records"]:
                raise ValueError("END_JBIG without JBIG data")
            page["jbig"].append(block)
            if image is not None:
                on_jbig(bytes(image))
            image = block = None
        else:
            key = str(kind)
            other = report["other_records"]
            other[key] = other.get(key, 0) + 1
    raise ValueError("truncated stream or missing END_DOC")


def differences(a, b, path=""):
    if isinstance(a, dict) and isinstance(b, dict):
        for key in sorted(a.keys() | b.keys()):
            yield from differences(a.get(key), b.get(key), f"{path}.{key}" if path else key)
    elif isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            yield f"{path}.count: {len(a)} -> {len(b)}"
        for i, (left, right) in enumerate(zip(a, b), 1):
            yield from differences(left, right, f"{path}[{i}]")
    elif a != b:
        yield f"{path}: {a} -> {b}"


def capture(path):
    with path.open("rb") as f:
        data = f.read(MAX_CAPTURE + 1)
    if len(data) > MAX_CAPTURE:
        raise ValueError("capture exceeds 128 MiB; use a small synthetic test page")
    return inspect(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("reference", type=Path, nargs="?", help="optional raw reference to compare against")
    args = parser.parse_args()
    try:
        report = capture(args.capture)
        if args.reference is None:
            print(json.dumps(report, indent=2))
        else:
            other = capture(args.reference)
            print(f"{args.capture.name} -> {args.reference.name}")
            print("\n".join(differences(report, other)) or "No differences in reported fields.")
    except (OSError, ValueError) as e:
        parser.exit(2, f"{parser.prog}: {e}\n")


if __name__ == "__main__":
    main()
