"""Inspect bounded synthetic OnePrint monochrome QPDL/0x11 captures.

Wire layout and decoding cross-checked against OpenPrinting/SpliX, revision
7a802180c7b50802aaa16bbd2b3e326237286730 (src/qpdl.cpp, tools/algo0x11.cpp).
No USB access; not a general QPDL parser or a model of printer acceptance.
"""
import hashlib
import struct

ENTER = b'@PJL ENTER LANGUAGE = QPDL\n'
END = b'\x09\x1b%-12345X'


def decode_11(data, size):
    if len(data) < 134:
        raise ValueError('short 0x11 band')
    seed, *distance = struct.unpack_from('<I64H', data)
    if not 0 < seed < len(data) - 132 or seed > size:
        raise ValueError('invalid 0x11 seed')
    out = bytearray(data[132:132 + seed])
    i = 132 + seed
    while i < len(data):
        counter = data[i]
        i += 1
        if counter & 128:
            if i == len(data):
                raise ValueError('truncated backreference')
            ref = data[i]
            i += 1
            count = 3 + (counter & 127) + ((ref & 192) << 1)
            dist = distance[ref & 63]
            if not 0 < dist <= len(out) or len(out) + count > size:
                raise ValueError('invalid 0x11 backreference')
            pattern = out[-dist:]
            out.extend((pattern * ((count + dist - 1) // dist))[:count])
        else:
            count = counter + 1
            if i + count > len(data) or len(out) + count > size:
                raise ValueError('invalid 0x11 literal')
            out.extend(data[i:i + count])
            i += count
    if len(out) != size:
        raise ValueError('incomplete 0x11 band')
    return out


def inspect(job, *, dpi=600, model=False, letter=False, blank=False, hp1136=False, dell=False):
    if hp1136:
        if dpi != 1200:
            raise ValueError('HP Laser MFP 1136 fixture is 1200 dpi only')
        width, band_count = (9984, 104) if letter else (9728, 110)
    else:
        width, band_count = {300: (2496, 28), 600: (4992, 55)}[dpi]
    if model:
        if dpi != 600:
            raise ValueError('ML-1915 fixture is 600 dpi only')
        width, band_count = (5104, 50) if letter else (4960, 54)
    if dell:
        if dpi != 600 or model or hp1136:
            raise ValueError('Dell fixture requires its own 600 dpi profile')
        width, band_count = (5000, 52) if letter else (4864, 55)
        # Golden 357-byte preamble from the 0.4.9 B1163-dellPJL factory image.
        if hashlib.sha256(job[:357]).hexdigest() != '399bd30afd3b6d33e9355a9dbf47019f180981f22c757a9033b48578115b8f5f':
            raise ValueError('unexpected Dell PJL options or line endings')
    if len(job) > 96 * 1024 or not job.startswith(b'\x1b%-12345X') or not job.endswith(END):
        raise ValueError('bad QPDL job framing')
    pjl, marker, data = job[:-len(END)].partition(ENTER.rstrip(b'\n') + b'\r\n' if dell else ENTER)
    if not marker:
        raise ValueError('missing QPDL PJL transition')
    if (model or hp1136) and (b'@PJL DEFAULT' in pjl or b'@PJL SET RET=NORMAL\n' not in pjl):
        raise ValueError('unexpected ML-1915 PJL options')
    pages, pos = [], 0
    while pos < len(data):
        h = data[pos:pos + 17]
        size = (2550, 3300) if letter else (2480, 3509 if (model or hp1136) else 3508)
        if dell and not letter:
            size = (2480, 3507)
        version, planes = (3, 1) if (model or hp1136 or dell) else (2, 0)
        expected = struct.pack('>BBHBHH8B', 0, dpi // 100, 1, 0 if letter else 2, *size,
                               1, 0, 0 if dell else 1, 0, 0, version, planes, dpi // 100)
        if h != expected or len(pages) >= 2:
            raise ValueError('unexpected QPDL page header')
        pos += 17
        bands = dots = 0
        last_seq = -1
        box = None
        while pos < len(data) and data[pos] == 12:
            if len(data) - pos < 11:
                raise ValueError('truncated band header')
            _, seq, w, rows, comp, n = struct.unpack_from('>BBHHBI', data, pos)
            pos += 11
            if not last_seq < seq < band_count or (not (model or hp1136) and seq != bands) or (w, rows, comp) != (width, 128, 0x11) or not 8 <= n <= len(data) - pos:
                raise ValueError('unexpected A4 band header')
            payload = data[pos:pos + n]
            pos += n
            if payload[:4] != bytes.fromhex('efcdab09') or sum(payload[:-4]) != int.from_bytes(payload[-4:], 'big'):
                raise ValueError('bad band signature or checksum')
            pixels = decode_11(payload[4:-4], w * rows // 8)
            for index, value in enumerate(pixels):
                if value == 255:
                    continue
                col, y = divmod(index, rows)
                y += seq * rows
                for bit in range(8):
                    if not value & (128 >> bit):
                        x = col * 8 + bit
                        dots += 1
                        box = (x, y, x + 1, y + 1) if box is None else (
                            min(box[0], x), min(box[1], y), max(box[2], x + 1), max(box[3], y + 1))
            last_seq = seq
            bands += 1
        if (not bands and not blank) or data[pos:pos + 3] != b'\x01\x00\x01':
            raise ValueError('bad QPDL page footer')
        pos += 3
        if dell:
            x = (200, 1000)[len(pages)]
            expected_box = (x, 246, x + 320, 386)
            if bands != band_count or (dots, box) != ((0, None) if blank else (44800, expected_box)):
                raise ValueError(f'unexpected Dell raster: {bands=} {dots=} {box=}')
        if model:
            source_x = (200, 1000)[len(pages)]
            expected_box = (source_x - 112, 141, source_x + 208, 281)
            if (bands, dots, box) != ((0, 0, None) if blank else (2, 44800, expected_box)):
                raise ValueError(f'unexpected ML-1915 raster: {bands=} {dots=} {box=}')
        if hp1136:
            source_x = (300, 1200)[len(pages)]
            expected_box = (source_x - 216, 37, source_x - 216 + 320, 177)
            if (bands, dots, box) != ((0, 0, None) if blank else (2, 44800, expected_box)):
                raise ValueError(f'unexpected HP 1136 raster: {bands=} {dots=} {box=}')
        pages.append(dict(version=h[14], planes=h[15], dpi=(h[16] * 100, h[1] * 100),
                          bands=bands, black=dots, box=box))
    if len(pages) != 2:
        raise ValueError('fixture must have two complete pages')
    return pages
