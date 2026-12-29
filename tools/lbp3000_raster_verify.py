#!/usr/bin/env python3
"""Pixel-exact offline check of the QEMU LBP3000 two-page synthetic fixture."""
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

STRIDE, HEIGHT, LEFT, TOP = 592, 6776, 96, 120
PAGE_PARAMS = (TOP, LEFT, STRIDE, HEIGHT, 4960, 7014)
HISCOA_PARAMS = bytes.fromhex('0104010100f98000')


def packets(data):
    offset = 0
    while offset < len(data):
        if len(data) - offset < 4:
            raise ValueError('short CAPT command header')
        cmd, size = struct.unpack_from('<HH', data, offset)
        limit = 0xff00 + 4 if cmd == 0xc0a0 else 16384
        if not 4 <= size <= min(limit, len(data) - offset):
            raise ValueError(f'invalid CAPT command length at offset {offset}')
        yield cmd, data[offset + 4:offset + size]
        offset += size


def verify_controls(capture):
    """Check the cold-start fixture against CAPT job/page milestones, not timing."""
    if len(capture) > 128 * 1024:
        raise ValueError('not a bounded LBP3000 fixture')
    expected = [
        (0xa1a1, b''), (0xa3a2, b''), (0xa2a0, bytes(8)),
        (0xe1a1, (1, 0)), (0xe0a6, b'\0\0'), (0xe0a3, b''), (0xe0a2, b''),
        (0xe0a4, b''), (0xe0a5, bytes.fromhex('eedbeaad') + bytes(12)),
    ]
    # 7 is the peer's previous page index; 0x1234 is its synthetic job ID.
    for number in (8, 9):
        expected += [(0xd0a9, None), (0xc0a0, None), (0xc0a4, b''), (0xe1a1, (2, number)),
                     (0xe0a7, struct.pack('<H', number)), (0xe1a1, (6, number))]
    expected += [(0xe1a1, (4, 9)), (0xe0a9, b'\x34\x12')]
    actual = []
    for cmd, data in packets(capture):
        if cmd in (0xe0a0, 0xa0a8) and not data:
            continue  # polling count varies with the peer and scheduling
        if cmd == 0xe1a1 and len(data) == 72 and data[17:20] == b'\x01\x34\x12':
            data = data[16], struct.unpack_from('<H', data, 4)[0]
        elif cmd in (0xd0a9, 0xc0a0) and data:
            data = None  # see pages() and verify() for parameter/raster validation
            if cmd == 0xc0a0 and actual and actual[-1] == (cmd, None):
                continue
        actual.append((cmd, data))
    for index, (got, want) in enumerate(zip(actual, expected), 1):
        if got != want:
            raise ValueError(f'CAPT control step {index}: got {got[0]:04x}, expected {want[0]:04x} (opcode or payload)')
    if len(actual) != len(expected):
        raise ValueError(f'CAPT control step count {len(actual)}, expected {len(expected)}')


def pages(capture):
    """Join C0A0 fragments before decoding; packet boundaries are not band boundaries."""
    raster = None
    page = 0
    if len(capture) > 128 * 1024:
        raise ValueError('not a bounded LBP3000 fixture')
    for cmd, data in packets(capture):
        if cmd == 0xd0a9:
            if raster is not None or page >= 2:
                raise ValueError('unexpected CAPT page parameter block')
            fields = list(packets(data))
            if [op for op, _ in fields] != [0xd0a0, 0xd0a4, 0xd0a1, 0xd0a2]:
                raise ValueError('unexpected nested CAPT command sequence')
            geom = fields[0][1]
            if len(geom) != 40 or struct.unpack_from('<6H', geom, 22) != PAGE_PARAMS:
                raise ValueError('unexpected CAPT page geometry')
            if fields[1][1] != HISCOA_PARAMS or fields[2][1] or fields[3][1]:
                raise ValueError('unexpected CAPT compression parameters')
            raster = bytearray()
        elif cmd == 0xc0a0:
            if raster is None or not data:
                raise ValueError('CAPT data outside a page or empty')
            raster.extend(data)
        elif cmd == 0xc0a4:
            if not raster or data:
                raise ValueError('invalid CAPT end-of-page command')
            page += 1
            yield bytes(raster)
            raster = None
    if page != 2 or raster is not None:
        raise ValueError(f'expected two complete CAPT pages, got {page}')


def expected_pixels(left):
    # The input fixture is white except 320x140 black at y=246. The driver
    # removes the top/left device margin and emits MSB-first one-bit pixels.
    row = bytearray(STRIDE)
    for x in range(left - LEFT, left - LEFT + 320):
        row[x // 8] |= 0x80 >> (x % 8)
    return bytes(STRIDE * (246 - TOP)) + bytes(row) * 140 + bytes(STRIDE * (HEIGHT - 246 + TOP - 140))


def verify(capture, decoder):
    compressed_pages = list(pages(capture))
    digests = []
    with tempfile.TemporaryDirectory(prefix='lbp3000-raster-') as tmp:
        src, dst = Path(tmp) / 'band-stream.bin', Path(tmp) / 'page.bin'
        for page, (compressed, left) in enumerate(zip(compressed_pages, (200, 1000)), 1):
            src.write_bytes(compressed)
            proc = subprocess.run([str(decoder.resolve(strict=True)), str(src), str(dst)],
                                  stderr=subprocess.DEVNULL, timeout=20)
            if proc.returncode:
                raise ValueError(f'independent decoder rejected CAPT page {page}, exit {proc.returncode}')
            raster = dst.read_bytes()
            expected = expected_pixels(left)
            if raster != expected:
                first = next((i for i, (a, b) in enumerate(zip(raster, expected)) if a != b), None)
                raise ValueError(f'page {page} pixels differ: bytes {len(raster)}/{len(expected)}, first differing byte {first}')
            digests.append(hashlib.sha256(raster).hexdigest())
    return digests


if __name__ == '__main__':
    import argparse

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    parser.add_argument('decoder', type=Path)
    args = parser.parse_args()
    with args.capture.open('rb') as source:
        capture = source.read(128 * 1024 + 1)
    verify_controls(capture)
    for i, digest in enumerate(verify(capture, args.decoder), 1):
        print(f'Page {i}: exact synthetic raster, SHA256 {digest}')
