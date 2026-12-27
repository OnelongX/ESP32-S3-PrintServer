#!/usr/bin/env python3
"""Verify the PJL envelope and decode all raster rows in the 7470D fixtures."""
from base64 import a85decode
from pathlib import Path
import re
import sys

UEL = b'\x1b%-12345X'
PAGE = re.compile(rb'%%Page: (\d+) \1\n<< /PageSize \[(\d+) (\d+)\] /Duplex false >> setpagedevice\n'
                  rb'.*?/Width (\d+) /Height (\d+) /BitsPerComponent 1 /Decode \[0 1\]\n'
                  rb'.*?\} exec\n([!-u\nz]+~>)\nend\ngrestore\nshowpage\n', re.S)


def decompress(data, expected):
    out = bytearray()
    i = 0
    while len(out) < expected:
        assert i < len(data), 'missing RLE end marker'
        code = data[i]
        i += 1
        assert code != 128, 'RLE ended before the image was complete'
        if code < 128:
            n = code + 1
            assert i + n <= len(data), 'incomplete literal packet'
            out.extend(data[i:i + n])
            i += n
        else:
            assert i < len(data), 'incomplete repeat packet'
            out.extend(bytes([data[i]]) * (257 - code))
            i += 1
        assert len(out) <= expected, 'RLE produced too much image data'
    assert len(data) == i + 1 and data[i] == 128, 'invalid RLE end marker'
    return bytes(out)


def expected_row(width, y, page, margin):
    row = bytearray(b'\xff' * ((width + 7) // 8))
    dither = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
    for x in range(width):
        # W8 gray 77 and RGB red both map to 131 after the midtone lift;
        # thresholds exceed 131 for Bayer indices 8..15 (50% black vs 11/16).
        midtone_black = dither[(y + margin) % 4][(x + margin) % 4] >= 8
        if page == 1:
            black = x < 400 or (400 <= x < 440 and midtone_black) or (x >= 480 and x // 8 % 2 == 0)
        else:
            black = x < 400 or (800 <= x < 1200 and midtone_black)
        if black:
            row[x // 8] ^= 128 >> (x % 8)
    return row


def check_corners(bits, page, width, height, margin, src_w, src_h):
    stride = (width + 7) // 8
    expected = bytearray(b'\xff' * (stride * height))
    right = src_w - 2 * margin - 7
    for y, left in ((5, 11), (src_h - 2 * margin - 6, 31)):
        for start, end in ((7, 7 + left), (right - left - 10, right)):
            for x in range(start, end):
                expected[y * stride + x // 8] ^= 128 >> (x % 8)
    assert bits == expected, (page, width, height, 'corner marker missing or shifted')


def check(path, paper, dims, margin, pages, blank=False, corners=None):
    data = path.read_bytes()
    assert data.startswith(UEL + b'@PJL JOB NAME="ESP32 Print Bridge"\r\n'
                           b'@PJL ENTER LANGUAGE = POSTSCRIPT\r\n%!PS-Adobe-3.0\n'), path
    tail = f'%%Trailer\n%%Pages: {pages}\n%%EOF\n'.encode() + UEL + b'@PJL EOJ NAME="ESP32 Print Bridge"\r\n' + UEL
    assert data.endswith(tail), path
    matches = list(PAGE.finditer(data))
    assert len(matches) == pages, (path, len(matches), pages)
    for index, match in enumerate(matches, 1):
        page, pw, ph, width, height = map(int, match.groups()[:5])
        landscape = corners is not None and index == 1
        assert page == index and (pw, ph) == paper, path
        assert (width, height) == (dims[::-1] if landscape else dims), path
        matrix = f'0 {height} {width} 0 0 0' if landscape else f'{width} 0 0 -{height} 0 {height}'
        assert f'/ImageMatrix [{matrix}]'.encode() in match[0], path
        stride = (width + 7) // 8
        encoded = match[6]
        assert b'currentfile /ASCII85Decode filter' in match[0], path
        assert all(len(line) <= 81 for line in encoded.splitlines()), path
        rle = a85decode(encoded, adobe=True)
        assert len(encoded) < len(rle) * 1.30, path
        bits = decompress(rle, stride * height)
        if corners:
            check_corners(bits, page, width, height, margin, *(corners[::-1] if landscape else corners))
            continue
        colored = 0 if blank else 100
        assert bits[stride * colored:] == b'\xff' * (stride * (height - colored)), path
        rows = [expected_row(width, y, page, margin) for y in range(4)]
        for y in range(colored):
            assert bits[y * stride:(y + 1) * stride] == rows[y % 4], (path, page, y)
    print(f'{path.name}: {pages} page(s), all raster pixels and job envelope verified')


if __name__ == '__main__':
    out = Path(sys.argv[1])
    for dpi in (300, 600):
        for letter in (0, 1):
            paper = (612, 792) if letter else (595, 842)
            short, long = (21590, 27940) if letter else (21000, 29700)
            margin = dpi // 6
            dims = tuple((v * dpi + 1270) // 2540 - 2 * margin for v in (short, long))
            # Rounded AirPrint sizes need not equal the device's nominal size.
            src = (17 * dpi // 2, 11 * dpi) if letter else (2480 * (dpi // 300), 7015 if dpi == 600 else 3508)
            check(out / f'corners-{dpi}-{letter}.prn', paper, dims, margin, 2, corners=src)
    check(out / 'brother-7470d-blank-300.prn', (595, 842), (2380, 3408), 50, 1, blank=True)
    check(out / 'brother-7470d-a4-300.prn', (595, 842), (2380, 3408), 50, 2)
    check(out / 'brother-7470d-letter-600.prn', (612, 792), (4900, 6400), 100, 1)
