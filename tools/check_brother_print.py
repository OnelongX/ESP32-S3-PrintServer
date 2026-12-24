"""Check firmware-generated HBP streams without sending anything to a printer.

The fixtures come from host/brother_host.c. There is no upstream hash to
compare against any more: every property below is re-derived from the stream
itself (job header, band framing, decoded pixels, exact trailer).
"""

import argparse
from pathlib import Path
import re

START = b'\x1b*b1030m'
END = b'1030M\x0c'
BAND = re.compile(rb'([0-9]+)w')
UEL = b'\x1b%-12345X'
BANNER = b'ESP32 Print Bridge'
BAND_BYTES = 16350
BAND_ROWS = 128
TOP_DOTS = 100

# Brother's own Linux filter (rawtobr3) uses two page set-ups; the model picks
# one. wake = NUL bytes ahead of the job, left = dots left of the raster.
FAMILIES = {
    '2010': {
        'nul': 128,
        'left': 72,
        'size': {'A4': (4760, 6815), 'LETTER': (4888, 6400)},
        'paper': lambda paper: b'@PJL SET PAPER = ' + paper.encode() + b'\n',
        'pcl': lambda paper: b'',
    },
    '2014': {
        'nul': 0,
        'left': 96,
        'size': {'A4': (4776, 6816), 'LETTER': (4912, 6400)},
        'paper': lambda paper: b'',
        'pcl': lambda paper: b'\x1b&l4096a%da6d1E' % (26 if paper == 'A4' else 2),
    },
}

# file tag, family, paper, dpi, pages, blank, dense
FIXTURES = [
    ('blank-300', '2010', 'A4', 300, 1, True, False),
    ('a4-600', '2010', 'A4', 600, 2, False, False),
    ('letter-300', '2010', 'LETTER', 300, 1, False, False),
    ('dense-600', '2010', 'A4', 600, 1, False, True),
    ('2240-600', '2010', 'A4', 600, 2, False, False),
    ('brlaser-600', '2010', 'A4', 600, 2, False, False),
    ('7380-dense', '2014', 'A4', 600, 1, False, True),
    ('7380-600', '2014', 'A4', 600, 2, False, False),
    ('7380-300', '2014', 'A4', 300, 1, False, False),
    ('2260-600', '2014', 'A4', 600, 2, False, False),
]


def head(family, paper):
    fam = FAMILIES[family]
    return (UEL + b'@PJL\n@PJL JOB NAME="' + BANNER + b'"\n'
            b'@PJL SET RAS1200MODE = OFF\n@PJL SET RESOLUTION = 600\n@PJL SET ECONOMODE = OFF\n'
            b'@PJL SET SOURCETRAY = AUTO\n@PJL SET MEDIATYPE = REGULAR\n'
            b'@PJL SET ORIENTATION = PORTRAIT\n' + fam['paper'](paper) +
            b'@PJL SET PAGEPROTECT = AUTO\n@PJL ENTER LANGUAGE = PCL\n'
            b'\x1bE' + fam['pcl'](paper) + b'\x1b&u600D\x1b*t600R')


TAIL = UEL + b'@PJL EOJ NAME="' + BANNER + b'"\n' + UEL


def pages(stream, stride, family, paper):
    nul = FAMILIES[family]['nul']
    want_head = head(family, paper)
    assert stream[:nul] == bytes(nul), 'wake bytes'
    assert stream[nul:nul + len(want_head)] == want_head, 'job header'
    cursor = nul + len(want_head)
    while stream.startswith(START, cursor):
        cursor += len(START)
        reference = bytearray(stride)
        page = []
        while not stream.startswith(END, cursor):
            header = BAND.match(stream, cursor)
            assert header is not None, (cursor, stream[cursor:cursor + 20])
            size = int(header[1])
            assert 2 < size <= BAND_BYTES + 2, size
            first = header.end()
            cursor = first + size
            band = iter(stream[first:cursor])
            count = (next(band) << 8) + next(band)
            assert 1 <= count <= BAND_ROWS, count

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
                        reference[at:at + n] = bytes([next(band)]) * n if repeat else bytes(next(band) for _ in range(n))
                        at += n
                page.append(bytes(reference))
            assert next(band, None) is None, 'unused bytes past last row'
        cursor += len(END)
        yield page
    # Nothing may follow the final UEL: a stray byte opens a new job and the
    # printer keeps showing "receiving data".
    assert stream[cursor:] == TAIL, stream[cursor:cursor + 80]


def expected(x, y, scale, page, blank, left):
    sx, sy = (x + left) // scale, (y + TOP_DOTS) // scale
    if blank or not ((130 <= sy < 210) if scale == 1 else (64 <= sy < 82)):
        return 0
    if ((sx // 13 + (sy if sy < 165 else 0) + page) % 5 == 1) or sx < 13:
        return 1
    if sy == 185 and 220 <= sx < 255:
        screen = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]
        return int(screen[(y + TOP_DOTS) % 4][(x + left) % 4] >= 8)
    return 0


def check(directory):
    for tag, family, paper, dpi, count, blank, dense in FIXTURES:
        raw = (directory / f'brother-{tag}.prn').read_bytes()
        left = FAMILIES[family]['left']
        width, height = FAMILIES[family]['size'][paper]
        scale = 600 // dpi
        stride = (width + 7) // 8
        decoded = list(pages(raw, stride, family, paper))
        assert len(decoded) == count, (tag, len(decoded))
        white = bytes(stride)
        for page, rows in enumerate(decoded):
            assert len(rows) == height, (tag, page, len(rows))
            for y, actual in enumerate(rows):
                sy = (y + TOP_DOTS) // scale
                if blank or not ((130 <= sy < 210) if scale == 1 else (64 <= sy < 82)):
                    assert actual == white, (tag, y, 'unwanted ink')
                    continue
                want = bytearray(stride)
                for x in range(width):
                    if dense:
                        sx = (x + left) // scale
                        bit = (sx * 73 + sy * 37 + sx * sy * 11) % 257 < 128
                    else:
                        bit = expected(x, y, scale, page, blank, left)
                    want[x // 8] |= bit << (7 - (x % 8))
                assert actual == want, (tag, page, y, 'decoded row differs')
            (directory / f'brother-{tag}-expected-{page + 1}.pbm').write_bytes(
                f'P4 {stride * 8} {height}\n'.encode() + b''.join(rows))
        print(f'PASS {tag}: {count} page(s), all decoded rows match, {len(raw)} wire bytes')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('fixture_dir', type=Path)
    check(p.parse_args().fixture_dir)
