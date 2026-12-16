"""Check firmware-generated HBP streams without sending anything to a printer."""

import argparse
import hashlib
from pathlib import Path
import re

START = b'\x1b*b1030m'
END = b'1030M\x0c'
BAND = re.compile(rb'([0-9]+)w')


def pages(stream, stride, max_size=4098):
    cursor = stream.index(START)
    assert stream[:128] == bytes(128)
    assert b'@PJL SET RESOLUTION = 600\n' in stream[:cursor]
    assert b'\x1b&l0S' in stream[:cursor]
    while stream.startswith(START, cursor):
        cursor += len(START)
        reference = bytearray(stride)
        page = []
        while not stream.startswith(END, cursor):
            header = BAND.match(stream, cursor)
            assert header is not None, (cursor, stream[cursor:cursor + 20])
            size = int(header[1])
            assert 2 < size <= max_size, size
            first = header.end()
            cursor = first + size
            band = iter(stream[first:cursor])
            count = (next(band) << 8) + next(band)
            assert 1 <= count <= 64

            def expand(value, marker):
                if value == marker:
                    extra = 255
                    while extra == 255:
                        extra = next(band)
                        value += extra
                return value

            for _ in range(count):
                edits = next(band)
                if edits == 255:
                    reference[:] = bytes(stride)
                else:
                    at = 0
                    for _ in range(edits):
                        op = next(band)
                        repeat = op >= 128
                        skip = expand((op >> 5) & 3, 3) if repeat else expand((op >> 3) & 15, 15)
                        n = (expand(op & 31, 31) + 2) if repeat else (expand(op & 7, 7) + 1)
                        at += skip
                        assert at + n <= stride, (at, n, stride)
                        reference[at:at+n] = bytes([next(band)]) * n if repeat else bytes(next(band) for _ in range(n))
                        at += n
                page.append(bytes(reference))
            assert next(band, None) is None, 'unused bytes past last row'
        cursor += len(END)
        yield page
    assert stream[cursor:].startswith(b'\x1b%-12345X@PJL\n@PJL EOJ '), stream[cursor:cursor+80]


def expected(x, y, scale, page, blank):
    sx, sy = (x + 67) // scale, (y + 133) // scale
    if blank or not ((130 <= sy < 210) if scale == 1 else (64 <= sy < 82)):
        return 0
    if ((sx // 13 + (sy if sy < 165 else 0) + page) % 5 == 1) or sx < 13:
        return 1
    if sy == 185 and 220 <= sx < 255:
        screen = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]
        return int(screen[(y + 133) % 4][(x + 67) % 4] >= 8)
    return 0


# Owl-Maintain/brlaser edf2770 job.cc + line.cc, same monochrome rows,
# job name "ESP32 Print Bridge", A4 simplex 600 dpi, AUTO/PLAIN.
REFERENCE = {
    '7380-300': '2e4b287f15343250f8b61eb12eb285acb0386e47c6401db3b9d2b48a05517d64',
    '7380-600': '9bd219cefe704bb583435d58ee70c9300dd4706673e72426a7fe133722af0183',
    '7380-dense': '2dc08133f88cda5741aabbc4effdb72772ced2795f5535c4f9ea530a1663fab8',
}


REFERENCE.update({k.replace('7380-', '7080-'): v for k, v in REFERENCE.items()})
REFERENCE.update({k.replace('7380-', 'brlaser-'): v for k, v in REFERENCE.items() if k.startswith('7380-')})


def check(directory):
    for name, paper, width, height, scale, count, blank in (
        ('blank-300', 'A4', 4827, 6816, 2, 1, True),
        ('7080-dense', 'A4', 4827, 6816, 1, 1, False),
        ('7080-300', 'A4', 4827, 6816, 2, 1, False),
        ('7080-600', 'A4', 4827, 6816, 1, 2, False),
        ('brlaser-dense', 'A4', 4827, 6816, 1, 1, False),
        ('brlaser-300', 'A4', 4827, 6816, 2, 1, False),
        ('brlaser-600', 'A4', 4827, 6816, 1, 2, False),
        ('7380-dense', 'A4', 4827, 6816, 1, 1, False),
        ('7380-300', 'A4', 4827, 6816, 2, 1, False),
        ('7380-600', 'A4', 4827, 6816, 1, 2, False),
        ('a4-600', 'A4', 4827, 6816, 1, 2, False),
        ('letter-300', 'LETTER', 4966, 6400, 2, 1, False),
    ):
        raw = (directory / f'brother-{name}.prn').read_bytes()
        if name in REFERENCE:
            assert hashlib.sha256(raw).hexdigest() == REFERENCE[name], name
        assert f'@PJL SET PAPER = {paper}\n'.encode() in raw
        stride = (width + 7) // 8
        decoded = list(pages(raw, stride, 16351 if name in REFERENCE else 4098))
        assert len(decoded) == count
        white = bytes(stride)
        for page, rows in enumerate(decoded):
            assert len(rows) == height, (name, page, len(rows))
            for y, actual in enumerate(rows):
                sy = (y + 133) // scale
                if blank or not ((130 <= sy < 210) if scale == 1 else (64 <= sy < 82)):
                    assert actual == white, (name, y, 'unwanted ink')
                    continue
                want = bytearray(stride)
                for x in range(width):
                    if name.endswith('-dense'):
                        sx = x + 67
                        bit = (sx * 73 + sy * 37 + sx * sy * 11) % 257 < 128
                    else:
                        bit = expected(x, y, scale, page, blank)
                    want[x // 8] |= bit << (7 - (x % 8))
                assert actual == want, (name, page, y, 'decoded row differs')
            (directory / f'brother-{name}-expected-{page + 1}.pbm').write_bytes(
                f'P4 {stride * 8} {height}\n'.encode() + b''.join(rows))
        print(f'PASS {name}: {count} page(s), all decoded rows match, {len(raw)} wire bytes')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('fixture_dir', type=Path)
    check(p.parse_args().fixture_dir)
