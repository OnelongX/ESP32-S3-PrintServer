"""Offline HP 1020 raster regression with independently placed ink dots."""
import os
import http.client
from contextlib import closing
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def page(dpi, height, rows, *, pwg=False):
    width = {300: 2480, 600: 4960, 1200: 9921}[dpi]
    if pwg:
        header = bytearray(1796)
        for offset, value in ((276, dpi), (280, dpi), (372, width), (376, height),
                              (384, 8), (388, 8), (392, width), (400, 18)):
            struct.pack_into(">I", header, offset, value)
    else:
        header = bytearray(32)
        header[0] = 8
        struct.pack_into(">III", header, 12, width, height, dpi)
    y = 0
    for start, count, dots in (*rows, (height, 0, ())):
        while y < start:
            blank = min(256, start - y)
            header.extend((blank - 1, 128))
            y += blank
        if not count:
            break
        header.append(count - 1)
        run = 0
        for x in sorted(dots):
            while run < x:
                white = min(x - run, 128)
                header.extend((white - 1, 255))
                run += white
            header.extend((0, 0))
            run += 1
        header.append(128)
        y += count
    return bytes(header)


def urf(*pages):
    return b"UNIRAST\0" + struct.pack(">I", len(pages)) + b"".join(pages)


def dots(width, height, ink):
    bitmap = bytearray(width // 8 * height)
    for x, y in ink:
        bitmap[y * (width // 8) + x // 8] |= 0x80 >> (x % 8)
    return bitmap


def header_values(job):
    offset = job.index(b"JZJZ") + 4
    offset += struct.unpack_from(">I", job, offset)[0]
    size, kind, count = struct.unpack_from(">III", job, offset)
    assert kind == 2
    items = dict(struct.unpack_from(">HxxI", job, offset + 20 + i * 12)
                 for i in range(count))
    stride, rows = struct.unpack_from(">II", job, offset + size + 20)
    return [items[i] for i in (12, 13, 16, 17, 18)], stride, rows


def ipp_request(path, op, document=b"", chunked=False):
    def attribute(tag, key, value):
        return struct.pack(">BH", tag, len(key)) + key + struct.pack(">H", len(value)) + value

    request = struct.pack(">HHIB", 0x200, op, 1, 1)
    request += attribute(0x47, b"attributes-charset", b"utf-8")
    request += attribute(0x48, b"attributes-natural-language", b"en")
    request += attribute(0x45, b"printer-uri", ("ipp://127.0.0.1:18632" + path).encode())
    if document:
        request += attribute(0x49, b"document-format", b"image/urf")
    request += b"\x03" + document
    with closing(http.client.HTTPConnection("127.0.0.1", 18632, timeout=10)) as connection:
        headers = {"Content-Type": "application/ipp"}
        if chunked:
            chunks = (request[offset:offset + 23] for offset in range(0, len(request), 23))
            connection.request("POST", path, chunks, headers, encode_chunked=True)
        else:
            connection.request("POST", path, request, headers)
        response = connection.getresponse()
        assert response.status == 200
        reply = response.read()
        assert struct.unpack_from(">I", reply, 4)[0] == 1
        return struct.unpack_from(">H", reply, 2)[0], reply


def attributes(data):
    fields = {}
    offset = 8
    while offset < len(data):
        tag = data[offset]
        offset += 1
        if tag == 3:
            break
        if tag < 16:
            continue
        size = struct.unpack_from(">H", data, offset)[0]
        offset += 2
        if size:
            key = data[offset:offset + size]
        offset += size
        size = struct.unpack_from(">H", data, offset)[0]
        offset += 2
        fields.setdefault(key, []).append(data[offset:offset + size])
        offset += size
    return fields


def check_ipp(tmp, legacy, hd_urf, expected_300, expected_hd):
    server = Path(tmp) / "ipp-server"
    subprocess.run([os.environ.get("CC", "gcc"), "-O2", "main/ipp.c",
                    "main/drivers/hp1020/raster.c", "main/drivers/hp1020/jbig_ar.c",
                    "-o", server], cwd=ROOT, check=True)
    work = Path(tmp) / "tests"
    work.mkdir()
    with subprocess.Popen([server], cwd=tmp) as process:
        try:
            for _ in range(30):
                try:
                    status, data = ipp_request("/ipp/print", 11)
                    break
                except ConnectionRefusedError:
                    assert process.poll() is None
                    time.sleep(.05)
            else:
                raise RuntimeError("IPP server did not start")
            assert status == 0
            sd = attributes(data)
            status, data = ipp_request("/ipp/hd", 11)
            assert status == 0
            hd = attributes(data)
            assert sd[b"printer-uuid"] != hd[b"printer-uuid"]
            assert sd[b"printer-resolution-default"] == [struct.pack(">IIB", 300, 300, 3)]
            assert hd[b"printer-resolution-default"] == [struct.pack(">IIB", 1200, 1200, 3)]
            assert hd[b"media-left-margin-supported"] == [struct.pack(">I", 407)]
            assert b"RS1200" in hd[b"urf-supported"]
            assert ipp_request("/ipp/print", 2, hd_urf)[0] == 0x411
            assert ipp_request("/ipp/hd", 2, hd_urf, chunked=True)[0] == 0
            assert (work / "job-1.zjs").read_bytes() == expected_hd
            assert ipp_request("/ipp/print", 2, legacy)[0] == 0
            assert (work / "job-2.zjs").read_bytes() == expected_300
            print("PASS IPP capability separation, legacy path, HD path and chunked request")
        finally:
            process.terminate()


with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / ("raster.exe" if os.name == "nt" else "raster")
    subprocess.run([os.environ.get("CC", "gcc"), "-O2", "-Wall", "-Werror",
                    "tests/ipp-raster.c", "main/drivers/hp1020/jbig_ar.c", "-o", exe],
                   cwd=ROOT, check=True)

    def render(mode, payload, valid=True):
        run = subprocess.run([exe, mode], input=payload, capture_output=True)
        assert run.returncode == (0 if valid else 1), run.stderr
        if not valid:
            assert not run.stdout
        return run.stdout

    # Crop both edges and preserve the half-step along a diagonal.
    rows = [(191, 1, (193,)), (192, 2, (191, 192, 193, 9727, 9728)),
            (194, 1, (193,)), (195, 1, (194,)), (13839, 1, (195,)),
            (13840, 1, (196,))]
    hd_bits = dots(9536, 6824, [(0, 0), (1, 0), (9535, 0), (1, 1), (2, 1), (3, 6823)])
    expected = render("dots-hd", hd_bits)
    assert header_values(expected) == ([9536, 6824, 2, 4768, 6824], 9600, 6824)
    hd_urf = urf(page(1200, 14031, rows))
    assert render("hd", hd_urf) == expected
    assert render("hd", b"RaS2" + page(1200, 14031, rows, pwg=True)) == expected
    assert render("hd", urf(page(1200, 14031, rows), page(1200, 14031, rows))) == expected * 2
    render("legacy", hd_urf, valid=False)
    render("hd", hd_urf[:-1], valid=False)
    render("hd", urf(page(1200, 14031, [(0, 1, (10000,))])), valid=False)

    legacy = urf(page(300, 3508, [(2, 1, (3,))]))
    expected_300 = render("dots-sd", dots(4960, 7016, [(6, 4), (7, 4), (6, 5), (7, 5)]))
    assert render("legacy", legacy) == expected_300 == render("hd", legacy)
    native_600 = urf(page(600, 7016, [(4, 1, (7,))]))
    assert render("hd", native_600) == render("dots-sd", dots(4960, 7016, [(7, 4)]))
    render("legacy", native_600, valid=False)
    print("PASS 300/600/1200 raster, URF/PWG, ZjStream headers, cropping, fragmented reads and malformed input")
    if "--ipp" in sys.argv:
        check_ipp(tmp, legacy, hd_urf, expected_300, expected)
