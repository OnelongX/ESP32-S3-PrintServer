#!/usr/bin/env python3
"""Check HP M125/M126 PCLmS fixtures without the firmware's encoder or a printer."""
import argparse
import re
import zlib
from pathlib import Path


def check(condition, message):
    if not condition:
        raise ValueError(message)


def decode_rle(data, width, height):
    out = bytearray()
    i = 0
    while i < len(data):
        code = data[i]
        i += 1
        if code == 128:
            check(i == len(data) and len(out) == width * height, 'invalid RLE EOD or pixel count')
            return out
        if code < 128:
            count = code + 1
            check(i + count <= len(data), 'truncated literal run')
            out.extend(data[i:i + count])
            i += count
        else:
            check(i < len(data), 'truncated repeated run')
            out.extend(bytes([data[i]]) * (257 - code))
            i += 1
        check(len(out) <= width * height, 'too many pixels in a strip')
    raise ValueError('missing RLE EOD')


def inspect(data, paper):
    width, media, top, left, body, image_w = ((4958, (595, 842), 125, 116, 6775, 4725) if paper == 'a4'
                                             else (5100, (612, 792), 116, 116, 6366, 4866))
    media_name = b'iso_a4_210x297mm' if paper == 'a4' else b'na_letter_8.5x11in'
    check(data.startswith(b'%PDF-1.7\n%PCLm 1.0\n'), 'not a PCLmS PDF stream')
    end = re.search(rb'\nstartxref\n(\d+)\n%%EOF\n\Z', data)
    check(end is not None, 'missing PDF trailer')
    xref = int(end[1])
    lines = data[xref:].split(b'\n')
    check(lines[:3] == [b'xref', b'0 1', b'0000000000 65535 f '], 'invalid xref section')
    first, n = map(int, lines[3].split())
    check(first == 3 and 0 < n <= 1000 and lines[4 + n] == b'1 2', 'unexpected xref layout')
    check(lines[7 + n:11 + n] == [b'trailer', b'<<', f'/Size {3 + n}'.encode(), b'/Root 1 0 R'],
          'bad xref count or PDF root')
    obj = {}
    for number, line in zip([*range(3, 3 + n), 1, 2], lines[4:4 + n] + lines[5 + n:7 + n]):
        m = re.fullmatch(rb'(\d{10}) 00000 n ', line)
        check(m is not None, f'invalid offset for object {number}')
        offset = int(m[1])
        prefix = f'{number} 0 obj\n'.encode()
        check(data.startswith(prefix, offset), f'bad offset for object {number}')
        obj[number] = offset + len(prefix)
    check(len(obj) == n + 2 and data.startswith(b'<<\n/Type /Catalog\n/Pages 2 0 R', obj[1]), 'bad catalog')

    def stream(number):
        header, sep, _ = data[obj[number]:obj[number] + 256].partition(b'\nstream\n')
        length = re.search(rb'/Length (\d+)\n', header)
        check(sep and length, f'bad stream header in object {number}')
        start = obj[number] + len(header) + len(sep)
        stop = start + int(length[1])
        check(data.startswith(b'endstream\nendobj\n', stop) or data.startswith(b'\nendstream\nendobj\n', stop),
              f'bad stream length in object {number}')
        return header, data[start:stop]

    kids = re.match(rb'<<\n/Count (\d+)\n/Kids \[ ([\d R]+)\]\n', data[obj[2]:xref])
    check(kids is not None, 'malformed PageTree')
    pages = list(map(int, re.findall(rb'(\d+) 0 R', kids[2])))
    check(int(kids[1]) == len(pages) == (2 if paper == 'a4' else 1), 'missing/extra pages')
    tickets = re.findall(rb'^%  PCLmS-Job-Ticket\n(.*?)^%  PCLmS-Job-Ticket-End\n', data, re.M | re.S)
    check(len(tickets) == len(pages), 'expected one ticket per page')
    for ticket in tickets:
        for field in (b'media-size-name: ' + media_name, b'printer-resolution: 600', b'print-color-mode: monochrome',
                      b'pclm-compression-method: RLE', b'strip-height: 64', b'margins-pre-applied: TRUE'):
            check(field + b'\n' in ticket, f'missing job field {field!r}')

    x_base = (200, 1000)
    for index, page in enumerate(pages):
        ph = data[obj[page]:data.index(b'\nendobj\n', obj[page])]
        check(f'/MediaBox [ 0 0 {media[0]} {media[1]} ]'.encode() in ph, 'bad page size')
        refs = re.findall(rb'/Image(\d+) (\d+) 0 R\n', ph)
        expected_height = [64, top - 64] + [64] * ((body + 63) // 64)
        check(len(refs) == len(expected_height), 'bad number of strips')
        content = stream(page + 1)[1]
        scale = b'0.120000 0 0 0.120000 0 0 cm\n'
        check(content.startswith(scale), 'bad placement resolution')
        moves = re.findall(rb'^(\d+) 0 0 (\d+) 0 (\d+) cm\n/Image(\d+) Do Q\n', content, re.M)
        check(len(moves) == len(refs), 'bad number of strip placements')
        y, anchor = 0, (media[1] * 600 + 71) // 72
        white = b'\xff' * width
        if paper == 'a4':
            x = x_base[index]
            patterned = white[:x] + bytes(320) + white[x + 320:]
        else:
            patterned = white[:left] + bytes((77 * (x % 256) + 150 * ((x // 2 + 85) % 256)
                                               + 29 * ((x * 7 + 31) % 256) + 128) // 256
                                              for x in range(left, left + image_w)) + white[left + image_w:]
        for i, ((ordinal, ref), sh, move) in enumerate(zip(refs, expected_height, moves)):
            ref = int(ref)
            check(int(ordinal) == i and ref == page + 2 + 2 * i, 'unexpected image order')
            visible = min(sh, top + body - y)
            anchor -= visible
            check(tuple(map(int, move)) == (width, visible, anchor, i), 'invalid strip placement')
            hdr, encoded = stream(ref)
            for key in (f'/Width {width}\n'.encode(), f'/Height {sh}\n'.encode(),
                        b'/ColorSpace /DeviceGray\n', b'/Filter /RunLengthDecode\n', b'/Subtype /Image\n'):
                check(key in hdr, f'invalid strip dictionary (object {ref})')
            check(stream(ref + 1)[1] == b'q /image Do Q\n', 'bad per-strip transform object')
            image = decode_rle(encoded, width, sh)
            expected = b''.join(patterned if 246 <= row < 386 else white for row in range(y, y + sh))
            check(image == expected, f'page {index + 1} pixels differ at strip {i}')
            y += sh
        print(f'PASS {paper} page {index + 1}: {y} decoded rows, exact pixels including margins and tail')
    return len(data), zlib.crc32(data)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paper', choices=('a4', 'letter'))
    parser.add_argument('file', type=Path)
    args = parser.parse_args()
    size, crc = inspect(args.file.read_bytes(), args.paper)
    print(f'PASS PCLmS syntax, xref, job tickets and raster: {size} bytes, CRC {crc:08x}')
