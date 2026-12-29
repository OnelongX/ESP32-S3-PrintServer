"""End-to-end QEMU smoke test for RAW, IPP, and web/eSCL scanning."""

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import gzip
from http.client import HTTPConnection, HTTPResponse, IncompleteRead
import hashlib
from pathlib import Path
import json
import os
import re
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlencode
import zlib

ROOT = Path(__file__).resolve().parent.parent


def ports(count):
    sockets = [socket.socket() for _ in range(count)]
    try:
        for sock in sockets:
            sock.bind(('127.0.0.1', 0))
        return [sock.getsockname()[1] for sock in sockets]
    finally:
        for sock in sockets:
            sock.close()


def http(port, method, path, body=None, ctype='application/xml', host=None, extra_headers=None):
    # A service that is just coming up can accept and close a connection; retry
    # briefly instead of treating that as a test failure.
    last = None
    for attempt in range(15):
        conn = HTTPConnection('127.0.0.1', port, timeout=35)
        try:
            headers = {'Content-Type': ctype, 'Connection': 'close'}
            if host is not None:
                headers['Host'] = host
            headers.update(extra_headers or {})
            conn.request(method, path, body, headers)
            r = conn.getresponse()
            return r.status, dict(r.getheaders()), r.read()
        except ConnectionError as e:
            last = e
            time.sleep(1)
        finally:
            conn.close()
    raise last


def check_web_connection_timeouts(web, air):
    # A dormant browser connection must release its worker, while IPP keeps
    # its existing polling window and an active web request may arrive slowly.
    # PSRAM-less cloud fixtures have room for one HTTP stack during a poll.
    # Exercise each timeout independently instead of reserving three stacks.
    for port in (web, air):
        conn = HTTPConnection('127.0.0.1', port, timeout=8)
        try:
            conn.request('GET', '/api/state')
            response = conn.getresponse()
            assert response.status == 200
            response.read()
            assert conn.sock is not None
            time.sleep(3.5)
            if port == web:
                conn.sock.settimeout(1)
                assert conn.sock.recv(1) == b'', 'idle web worker retained'
            else:
                conn.request('GET', '/api/state')
                response = conn.getresponse()
                assert response.status == 200
                response.read()
        finally:
            conn.close()
    with socket.create_connection(('127.0.0.1', web), timeout=8) as partial:
        partial.sendall(b'GET /api/state HTTP/1.1\r\nHost: localhost\r\n')
        time.sleep(3.5)
        partial.sendall(b'Connection: close\r\n\r\n')
        response = HTTPResponse(partial)
        response.begin()
        assert response.status == 200, 'active request timeout shortened'
        response.read()
    print('PASS web idle release, IPP keep-alive and slow active web headers')


def ipp_request(op, doc=None, path="/ipp/print", job_id=None, doc_format="image/urf", job_name=None):
    def field(tag, name, data):
        return bytes([tag]) + struct.pack('!H', len(name)) + name + struct.pack('!H', len(data)) + data
    fields = [field(0x47, b'attributes-charset', b'utf-8'),
              field(0x48, b'attributes-natural-language', b'en'),
              field(0x45, b'printer-uri', b'ipp://localhost' + path.encode())]
    if job_name is not None:
        fields.append(field(0x42, b'job-name', job_name))
    if job_id is not None:
        fields.append(field(0x21, b'job-id', struct.pack('!I', job_id)))
    if op == 6:
        fields.append(field(0x22, b'last-document', bytes([1])))
    if doc is not None:
        fields.append(field(0x49, b'document-format', doc_format.encode('ascii')))
    return struct.pack('!BBHI', 1, 1, op, 42) + b'\x01' + b''.join(fields) + b'\x03' + (doc or b'')


def ipp(port, op, doc=None, path='/ipp/print', uri=None, job_id=None, doc_format='image/urf'):
    status, _, reply = http(port, 'POST', path, ipp_request(op, doc, uri or path, job_id, doc_format), 'application/ipp')
    assert status == 200 and len(reply) >= 9, (status, reply[:100])
    assert struct.unpack_from('!I', reply, 4)[0] == 42, reply[:8]
    return struct.unpack_from('!H', reply, 2)[0], reply


def check_led(web, expected):
    host, path = 'qemu.local', '/api/settings/led'
    def led():
        code, _, body = http(web, 'GET', path, host=host)
        assert code == 200, code
        return json.loads(body)
    current = led()
    assert current['enabled'] is expected
    target = not expected
    for token, status in [('bad', 400), (current['token'], 200), (current['token'], 200)]:
        code, _, body = http(web, 'POST', path, urlencode(dict(token=token, enabled=int(target))),
                             'application/x-espprint-settings', host)
        assert code == status, code
        if status == 200:
            assert json.loads(body)['enabled'] is target
        assert led()['enabled'] is (expected if status == 400 else target)
    print('PASS LED default, CSRF, absolute write and readback', expected, '->', target)


def check_mobile_ipp(air, job):
    def attr(tag, name, value):
        return struct.pack('!BH', tag, len(name)) + name + struct.pack('!H', len(value)) + value

    def ask(op, args, job_id=None):
        request = ipp_request(op, job_id=job_id)[:-1] + args + b'\x03'
        code, _, data = http(air, 'POST', '/ipp/print/', request, 'application/ipp')
        assert code == 200 and data[2:4] == b'\x00\x00', (code, data[:32])
        return data

    ask(4, attr(0x49, b'document-format', b'Image/URF') + b'\x02' +
        attr(0x44, b'print-color-mode', b'auto'))
    query = attr(0x44, b'requested-attributes', b'job-description')
    data = ask(9, query, job['id'])
    assert attr(0x21, b'job-id', struct.pack('!I', job['id'])) in data
    assert attr(0x23, b'job-state', struct.pack('!I', 9)) in data
    assert b'job-completed-successfully' in data
    assert b'job-state' in ask(10, query + attr(0x44, b'which-jobs', b'completed'))
    print('PASS mobile IPP Validate-Job and polling by job-description')


def check_print_quality(web, air, expected, new):
    host, path = 'qemu.local', '/api/settings/print'
    status, _, body = http(web, 'GET', path, host=host)
    assert status == 200, status
    prefs = json.loads(body)
    assert prefs['defaultDpi'] == expected

    def check(dpi):
        code, attrs = ipp(air, 11)
        assert code == 0
        value = b'printer-resolution-default\x00\x09' + struct.pack('!IIB', dpi, dpi, 3)
        assert value in attrs, dpi
        routes = json.loads(http(web, 'GET', '/api/settings/printer-queues', host=host)[2])
        assert routes['defaultDpi'] == dpi and routes['dpi300'] and routes['dpi600']

    def post(dpi, token=prefs['token']):
        return http(web, 'POST', path, urlencode(dict(token=token, dpi=dpi)),
                    'application/x-espprint-settings', host)

    assert post(new, 'bad')[0] == 400
    for bad in ('0', '301', '6000', '300x'):
        assert post(bad)[0] == 400
    check(expected)
    status, _, result = post(new)
    assert status == 200 and json.loads(result)['defaultDpi'] == new
    check(new)
    if new == 300:
        assert ipp(air, 2, urf_page(8))[0] == 0
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        check_mobile_ipp(air, job)
        diag = job['diagnostic']
        assert job['state'] == 'completed' and diag['driver_end_ok'] and diag['bytes_out'] > 0
        assert (diag['dpi'], diag['width'], diag['height'], diag['lines']) == (300, 2480, 3508, 3508)
    print(f'PASS default dpi {expected} -> {new}, IPP and workbench, invalid values rejected')


def check_7470d_landscape(web, air, wait_for):
    # Same marks as the first page of corners-600-0.prn, sent through IPP/URF.
    w, h = 7015, 4960

    def run(n, value):
        full, rest = divmod(n, 128)
        return bytes([127, value]) * full + (bytes([rest - 1, value]) if rest else b'')

    def blank(n):
        full, rest = divmod(n, 256)
        return b'\xff\x80' * full + (bytes([rest - 1, 128]) if rest else b'')

    def row(left):
        right = left + 10
        return (b'\x00' + run(107, 255) + run(left, 0) + run(w - 214 - left - right, 255)
                + run(right, 0) + b'\x80')

    doc = b'UNIRAST\0' + struct.pack('!I', 1) + bytes([8]) + bytes(11)
    doc += struct.pack('!III', w, h, 600) + bytes(8)
    doc += blank(105) + row(11) + blank(h - 212) + row(31) + blank(105)
    code, _ = ipp(air, 2, doc)
    job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
    assert code == 0 and (job['state'], job['pages']) == ('completed', 1), job
    diag = job['diagnostic']
    assert (diag['width'], diag['height'], diag['lines'], diag['dpi']) == (w, h, h, 600), diag
    assert diag['driver_end_ok'] and diag['bytes_out'] == 85133, diag
    wait_for('QEMU_JOB bytes=85133 crc32=0ab25db0 ok=1', 5)
    print('PASS 7470D IPP landscape A4, 7015x4960 at 600 dpi, four-corner host CRC')


def check_job_snapshot(web, air):
    # Six long, escaped job labels must leave room for the other state sources.
    label = b'\t' * 36 + b'"' * 27
    for _ in range(6):
        status, _, reply = http(air, 'POST', '/ipp/print', ipp_request(5, job_name=label), 'application/ipp')
        assert status == 200 and reply[2:4] == b'\0\0'
        latest = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert latest['name'] == label.decode()
        assert ipp(air, 8, job_id=latest['id'])[0] == 0
    raw = http(web, 'GET', '/api/state')[2]
    state = json.loads(raw)
    assert len(state['printer']['jobs']) == 6 and state['scan']['scanner'] and 'target' in state
    print(f'PASS six escaped job labels and scanner/target state in {len(raw)} bytes')


def check_web_scan(web, wait_for):
    assert json.loads(http(web, 'GET', '/scan/status')[2])['scanner'] is True
    status, _, body = http(web, 'POST', '/scan/last?paper=card&dpi=150')
    assert status == 202, (status, body)
    scan = json.loads(body)['id']
    wait_for('QEMU_BROTHER_SCAN violations=0 closed=1', 15)
    for _ in range(100):
        state = json.loads(http(web, 'GET', '/scan/status')[2])
        if state['state'] != 'scanning':
            break
        time.sleep(0.05)
    assert state['state'] == 'done' and state['id'] == scan and state['lines'] == 425, state
    assert state['phase'] == 'brother_close', state
    status, headers, kept = http(web, 'GET', f'/scan/last.jpg?id={scan}')
    assert status == 200 and headers['Content-Type'] == 'image/jpeg', (status, headers)
    assert kept.startswith(b'\xff\xd8') and kept.endswith(b'\xff\xd9') and len(kept) > 1000, len(kept)
    assert b'\xff\xc0\x00\x11\x08' + struct.pack('!HH', 425, 600) in kept
    status, headers, streamed = http(web, 'GET', '/scan/stream.jpg?paper=card&dpi=150')
    assert status == 200 and headers['Content-Type'] == 'image/jpeg' and streamed == kept, status
    wait_for('QEMU_BROTHER_SCAN violations=0 closed=2', 15)
    print(f'PASS Brother short page trailer: kept and streamed {len(kept)}-byte JPEG, sessions closed')
    def details():
        return [e for e in json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])['events']
                if e['kind'] == 'brother_reject']
    assert not details()
    assert http(web, 'POST', '/test/scan-bad-record', b'')[0] == 204
    status, _, body = http(web, 'POST', '/scan/last?paper=card&dpi=150', b'')
    assert status == 202, (status, body)
    job = json.loads(body)['id']
    wait_for('QEMU_BROTHER_SCAN violations=0 closed=3', 15)
    for _ in range(100):
        st = json.loads(http(web, 'GET', '/scan/status')[2])
        if st['state'] != 'scanning': break
        time.sleep(0.05)
    assert st['id'] == job and st['state'] == 'failed' and st['phase'] == 'brother_read', st
    assert st['lines'] == st['last'] == 0 and not st['last_id'], st
    assert http(web, 'GET', f'/scan/last.jpg?id={job}')[0] == 404
    event, = details()
    assert {k:v for k,v in event.items() if k != 's'} == {
        'kind':'brother_reject', 'label':'packet_size', 'a':65535, 'b':3856,
        'row':0, 'header':0x12, 'declared':65535}, event
    print('PASS Brother protocol rejection: typed detail, read phase, no partial retained JPEG')
    assert http(web,'POST','/test/scan-stall-payload',b'')[0]==204
    status,_,body=http(web,'POST','/scan/last?paper=card&dpi=150',b''); assert status==202
    job=json.loads(body)['id']
    wait_for('QEMU_BROTHER_SCAN violations=0 closed=4',20)
    for _ in range(100):
        st=json.loads(http(web,'GET','/scan/status')[2])
        if st['state']!='scanning': break
        time.sleep(.05)
    assert st['id']==job and st['state']=='failed' and st['error']=='timeout' and not st['last'],st
    waits=[e for e in json.loads(http(web,'GET','/api/usb-diagnostics')[2])['events'] if e['kind']=='brother_wait']
    event,=waits
    assert (event['a'],event['b'],event['label'],event['planes'],event['missing'])==(16,425,'payload',1,603),event
    assert event['zlp']>0 and event['polls']==0 and event['bed_max']>=425,event
    assert 'trailer_hex' not in event,event
    print('PASS Brother terminal wait: partial plane, missing bytes, wire geometry and ZLP vs timeout')
    assert http(web,'POST','/test/scan-missing-marker',b'')[0]==204
    status,_,body=http(web,'POST','/scan/last?paper=card&dpi=150',b''); assert status==202
    job=json.loads(body)['id']
    wait_for('QEMU_BROTHER_SCAN violations=0 closed=5',20)
    for _ in range(100):
        st=json.loads(http(web,'GET','/scan/status')[2])
        if st['state']!='scanning': break
        time.sleep(.05)
    assert st['id']==job and st['state']=='failed' and st['error']=='timeout' and st['lines']==425 and not st['last'],st
    event=next(e for e in json.loads(http(web,'GET','/api/usb-diagnostics')[2])['events'] if e['kind']=='brother_wait')
    assert (event['a'],event['b'],event['label'],event['missing'])==(425,425,'trailer_marker',1),event
    assert 'trailer_hex' not in event,event
    assert http(web,'GET',f'/scan/last.jpg?id={job}')[0]==404
    print('PASS Brother missing page end marker: no partial JPEG retained after full raster')


def check_missing_start_reply(web):
    for cancel in (False, True):
        assert http(web, 'POST', '/test/scan-no-start-reply', b'')[0] == 204
        status, _, body = http(web, 'POST', '/scan/last?paper=card&dpi=150', b'')
        assert status == 202, (status, body)
        job = json.loads(body)['id']
        target = 'canceled' if cancel else 'failed'
        sent = False
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            st = json.loads(http(web, 'GET', '/scan/status')[2])
            assert st['id'] == job, st
            if st['state'] == target:
                break
            assert st['state'] == 'scanning', st
            if cancel and not sent and st['phase'] == 'StartJob' and st['usb_ep'] == 0x88:
                assert http(web, 'POST', '/scan/cancel', b'')[0] == 200
                sent = True
            time.sleep(0.04)
        assert st['state'] == target and sent == cancel, st
        assert st['phase'] == 'StartJob' and st['usb_ep'] == 0x88 and st['lines'] == 0, st
        assert st['last'] == 0 and not st['last_id'] and http(web, 'GET', f'/scan/last.jpg?id={job}')[0] == 404, st
    print('PASS missing StartJob reply: timeout and cancel terminate, endpoint retained, no partial JPEG kept')


def check_escl_error(web, settings):
    def new_job():
        code, headers, body = http(web, 'POST', '/eSCL/ScanJobs', settings)
        assert code == 201, (code, body)
        return headers['Location']

    for bad in (b'<Width>2147483648</Width>', b'<Height>256px</Height>', b'<XOffset>-1</XOffset>'):
        assert http(web, 'POST', '/eSCL/ScanJobs', b'<ScanSettings>' + bad + b'</ScanSettings>')[0] == 409
    for bad in (settings + b' ' * 2048, settings + b'\0'):
        assert http(web, 'POST', '/eSCL/ScanJobs', bad)[0] == 400
    code, headers, body = http(web, 'POST', '/eSCL/ScanJobs', b'<ScanSettings><XOffset>1</XOffset>'
                              b'<Width>2147483647</Width></ScanSettings>')
    assert code == 201, (code, body)  # clip without overflowing offset + width
    assert http(web, 'DELETE', headers['Location'])[0] == 200

    location = new_job()
    assert http(web, 'POST', '/test/scan-no-start-reply', b'')[0] == 204
    try:
        status, _, jpeg = http(web, 'GET', location + '/NextDocument')
    except IncompleteRead as exc:
        assert not exc.partial.endswith(b'\xff\xd9')
    else:
        raise AssertionError(f'failed eSCL scan returned a complete HTTP response: {status}, {len(jpeg)} bytes')
    scan = json.loads(http(web, 'GET', '/scan/status')[2])
    assert (scan['state'], scan['phase'], scan['error'], scan['lines'], scan['last']) == (
        'failed', 'StartJob', 'timeout', 0, 0), scan
    assert not scan['last_id'] and http(web, 'GET', '/scan/last.jpg')[0] == 404
    _, _, status = http(web, 'GET', '/eSCL/ScannerStatus')
    job = next(j for j in status.split(b'<scan:JobInfo>') if location.encode() in j)
    assert b'<pwg:JobState>Aborted</pwg:JobState>' in job and b'<pwg:ImagesCompleted>0<' in job, job
    assert http(web, 'GET', location + '/NextDocument')[0] == 404
    status, headers, jpeg = http(web, 'GET', new_job() + '/NextDocument')
    assert status == 200 and headers['Content-Type'] == 'image/jpeg' and jpeg.endswith(b'\xff\xd9')
    print('PASS eSCL: invalid geometry/body rejected; timeout aborts transfer, next job succeeds')


def check_scan_disconnect(web, wait_for):
    # Reset the actual HTTP connection after it has delivered raster data,
    # rather than closing during queue admission or before StartJob.
    before = wait_for('QEMU_SCAN violations=0', 2).count('QEMU_SCAN violations=0')
    with socket.create_connection(('127.0.0.1', web), timeout=12) as client:
        client.sendall(b'GET /scan/stream.jpg?paper=a4&dpi=150 HTTP/1.1\r\n'
                       b'Host: localhost\r\nConnection: close\r\n\r\n')
        with HTTPResponse(client) as response:
            response.begin()
            jpeg = response.read(4096)
            assert response.status == 200 and len(jpeg) == 4096 and jpeg.startswith(b'\xff\xd8')
            client.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('hh' if os.name == 'nt' else 'ii', 1, 0))
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        st = json.loads(http(web, 'GET', '/scan/status')[2])
        if st['state'] != 'scanning':
            break
        time.sleep(.15)
    assert st['state'] == 'canceled' and st['phase'] == 'read_image' and not st['last'], st
    status, _, jpeg = http(web, 'GET', '/scan/stream.jpg?paper=card&dpi=150')
    assert status == 200 and jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9')
    log = wait_for('QEMU_SCAN violations=0', 2)
    assert log.count('QEMU_SCAN violations=0') == before + 2 and not re.search(r'QEMU_SCAN violations=[1-9]', log), log[-2500:]
    print('PASS active web scan disconnect: canceled during image read; next scan complete')


def check_full_page_scans(web, wait_for):
    # Reference hashes from host/scan_host (synthetic test page, quality 85).
    # Both images exceed the 48 KiB QEMU ring, so these also exercise wrapping.
    cases = (
        ('letter', 2550, 3300, 367685, '371fe8996e24c06b7e7e45fa3b2f9f5c63d19302c269bf4e3db5a47a1bad3f9c'),
        ('a4', 2480, 3508, 376798, 'd328b80c5afaa4783401cae38014f4f3e7eb9edf5b5a511b3458771e063642f4'),
    )
    for paper, width, height, size, digest in cases:
        status, headers, jpeg = http(web, 'GET', f'/scan/stream.jpg?paper={paper}&dpi=300')
        assert status == 200 and headers['Content-Type'] == 'image/jpeg', (status, headers)
        st = json.loads(http(web, 'GET', '/scan/status')[2])
        assert (st['state'], st['phase'], st['width'], st['height'], st['lines'], st['bytes']) == (
            'done', 'EndJob', width, height, height, size), st
        assert len(jpeg) == size and hashlib.sha256(jpeg).hexdigest() == digest, (paper, len(jpeg))
        print(f'PASS Canon 300 dpi {paper}: {len(jpeg)} bytes identical to host JPEG')
    log = wait_for('QEMU_SCAN violations=0', 5)
    assert not re.search(r'QEMU_SCAN violations=[1-9]', log), log[-2500:]


def urf_page(depth):
    # One synthetic A4 page with a white run repeated up to 256 times per group.
    repeats = [256] * (3508 // 256) + [3508 % 256]
    doc = b'UNIRAST\0' + struct.pack('!I', 1) + bytes([depth]) + bytes(11)
    doc += struct.pack('!III', 2480, 3508, 300) + bytes(8)
    doc += b''.join(bytes([n - 1, 128]) for n in repeats)
    return doc


def check_raster_600(air, web, wait_for):
    # Identical synthetic RGB pixels and dimensions, sent as URF and PWG.
    # This tests both decoders; it does not compare two independent filter outputs.
    width, height, dpi = 4960, 7016, 600

    def run(count, pixel):
        whole, tail = divmod(count, 128)
        return (b'\x7f' + pixel) * whole + (bytes([tail - 1]) + pixel if tail else b'')

    margin = run(256, b'\xff\xff\xff')
    ink = margin + b''.join(run(1112, color) for color in (
        b'\x40\x60\x80', b'\xc0\x40\xa0', b'\x80\xa0\x40', b'\xc0\x90\x10')) + margin
    rows = b'\xff\x80' + (b'\x01' + ink) * 1200 + b'\x00\x80' * 4360
    urf = b'UNIRAST\0' + struct.pack('!I', 1) + bytes([24, 1]) + bytes(10)
    urf += struct.pack('!III', width, height, dpi) + bytes(8)
    pwg = bytearray(1796)
    for offset, value in ((276, dpi), (280, dpi), (372, width), (376, height),
                          (384, 8), (388, 24), (392, width * 3), (400, 19), (420, 3)):
        struct.pack_into('!I', pwg, offset, value)
    for fmt, header in (('image/urf', urf), ('image/pwg-raster', b'RaS2' + pwg)):
        before = wait_for('QEMU_JOB bytes=', 2).count('QEMU_JOB bytes=')
        doc = header + rows
        status, _ = ipp(air, 2, doc, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert status == 0 and (job['state'], job['pages'], job['bytes']) == ('completed', 1, len(doc)), job
        diagnostic = job['diagnostic']
        assert diagnostic['result'] == 'complete' and diagnostic['bytes_out'] == 718647, diagnostic
        log = wait_for('QEMU_JOB bytes=718647 crc32=55c86d56 ok=1', 5)
        results = [line for line in log.splitlines() if 'QEMU_JOB bytes=' in line]
        assert len(results) == before + 1 and 'bytes=718647 crc32=55c86d56 ok=1' in results[-1], results[-2:]
        print(f'PASS synthetic {fmt} RGB 600 dpi: input={len(doc)}, output=718647 bytes, CRC 55c86d56')


def two_page_gray_a4(fmt, dpi=600, *, omit_second=False):
    # The same A4 fixture goes through two distinct raster decoders.
    # Two pages with the black rectangle at different x offsets catch a lost,
    # blank or accidentally repeated second page in the independent decoder.
    if dpi not in (300, 600):
        raise ValueError('fixture resolution must be 300 or 600 dpi')
    w, h = (4961, 7016) if dpi == 600 else (2480, 3508)

    def repeat_rows(count, data):
        groups, rest = divmod(count, 256)
        return (b'\xff' + data) * groups + (bytes([rest - 1]) + data if rest else b'')

    def repeat_pixels(count, pixel):
        groups, rest = divmod(count, 128)
        return bytes([127, pixel]) * groups + (bytes([rest - 1, pixel]) if rest else b'')

    if fmt == 'image/urf':
        magic = b'UNIRAST\0' + struct.pack('!I', 2)
        header = bytes([8]) + bytes(11) + struct.pack('!III', w, h, dpi) + bytes(8)
    else:
        magic, header = b'RaS2', bytearray(1796)
        for offset, value in ((276, dpi), (280, dpi), (372, w), (376, h), (384, 8),
                              (388, 8), (392, w), (400, 18), (420, 1)):
            struct.pack_into('!I', header, offset, value)
    pages = []
    for x in (200, 1000):
        row = repeat_pixels(x, 255) + repeat_pixels(320, 0) + b'\x80'
        pages.append(header + repeat_rows(246, b'\x80') + repeat_rows(140, row)
                     + repeat_rows(h - 386, b'\x80'))
    return magic + b''.join(pages[:1] if omit_second else pages)


def check_hp1020(raw, air, web, wait_for, output, decoder):
    from zjstream_inspect import inspect

    path = '/test/hp1020.prn'
    diag = json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])
    assert (diag['vid'], diag['pid'], diag['driver']) == (0x03f0, 0x2b17, 'hp-zjstream'), diag
    status, attrs = ipp(air, 0x000b)
    assert status == 0 and b'HP LaserJet 1020 / ZjStream' in attrs
    assert http(web, 'GET', path)[0] == 404
    captures = []
    for fmt in ('image/urf', 'image/pwg-raster'):
        doc = two_page_gray_a4(fmt)
        status, _ = ipp(air, 2, doc, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert status == 0 and (job['state'], job['pages'], job['bytes']) == ('completed', 2, len(doc)), job
        status, headers, capture = http(web, 'GET', path)
        assert status == 200 and headers.get('Content-Type') == 'application/octet-stream', (status, headers)
        assert job['diagnostic']['bytes_out'] == len(capture)
        rep = inspect(capture)
        assert rep['magic'] == 'JZJZ' and rep['doc_items'] == 3 and len(rep['pages']) == 2, rep
        for page in rep['pages']:
            f = page['fields']
            assert (f['dpi_x'], f['dpi_y'], f['video_x'], f['video_y']) == (600, 600, 4961, 7016), f
            jb, = page['jbig']
            assert jb['planes'] == 1 and jb['bid_bytes'] > 0, jb
        wait_for(f'QEMU_JOB bytes={len(capture)} crc32={zlib.crc32(capture):08x} ok=1', 5)
        captures.append(capture)
        print(f'PASS HP 1020 {fmt}: two 600 dpi pages, {len(capture)} bytes ZjStream')
    first, second = captures
    assert first == second, 'identical URF and PWG pixels must generate identical jobs'
    if decoder:
        verify_hp1020_pixels(first, decoder)
    # Backend success is not IPP job success: the driver may finalize a partial
    # page so it can eject. Check the terminal job state, not only its print reply.
    status, _ = ipp(air, 2, two_page_gray_a4('image/urf')[:-1])
    job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
    assert (job['state'], job['pages'], job['diagnostic']['result']) == ('aborted', 1, 'read-error'), job
    print(f'PASS HP 1020 truncated URF: job aborted, read-error (response 0x{status:04x})')
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.sendall(first)
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    wait_for(f'QEMU_RAW bytes={len(first)} crc32={zlib.crc32(first):08x} abort=0', 10)
    assert http(web, 'GET', path)[0] == 404, 'RAW does not publish the IPP capture'
    print('PASS HP 1020 RAW 9100: byte count and CRC unchanged')
    if output:
        output.write_bytes(first)


def check_g3810(raw, air, web, wait_for):
    wait_for('QEMU_DRIVER_PROBE canon-g3010-ivec 8792 '
             '4b74031295cc711197cb69f24de1ef9dbb6f04a730b95aa717943c7d2ffe7ccd', 5)
    diag = json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])
    assert (diag['claimed'], diag['vid'], diag['pid'], diag['driver']) == (True, 0x04A9, 0x183B, 'canon-g3010-ivec'), diag
    assert any((e['kind'], e['a'], e['b']) == ('scan_if', 0, 0x0788) for e in diag['events']), diag
    status, headers, body = http(web, 'GET', '/api/usb-printer')
    expected = {'connected': True, 'model': 'Canon G3810', 'vid': 0x04a9, 'pid': 0x183b,
                'driver': 'canon-g3010-ivec', 'scan': True}
    assert status == 200 and json.loads(body) == expected, (status, body)
    assert {k.lower(): v for k, v in headers.items()}.get('cache-control') == 'no-store', headers
    assert http(web, 'POST', '/api/usb-printer')[0] == 405
    print('PASS G3810 local automatic USB match and independent scan status with no cloud consent')

    queue = '/ipp/queues/1'
    for event, want in (
        ('unplug', {'connected': False}),
        ('plug', expected),
        ('unplug', {'connected': False}),
        ('plug-conflict', dict(expected, driver="")),
        ('unplug', {'connected': False}),
        ('plug', expected),
    ):
        assert http(web, 'POST', '/test/g3810-' + event)[0] == 204, event
        status, _, body = http(web, 'GET', '/api/usb-printer')
        assert status == 200 and json.loads(body) == want, (event, body)
        scan = json.loads(http(web, 'GET', '/scan/status')[2])
        assert scan['scanner'] == want.get('scan', False), (event, scan)
        exists = bool(want.get('driver'))
        status, _, body = http(web, 'POST', queue, ipp_request(0x000b, path=queue), 'application/ipp')
        assert status == (200 if exists else 404), (event, status, body[:100])
        if exists:
            assert struct.unpack_from('!H', body, 2)[0] == 0 and b'Canon G3010 series' in body, event
    assert wait_for('QEMU_SELFTEST ipp ready', 5).count('QEMU_SELFTEST ipp ready') == 1
    print('PASS G3810 simulated USB hotplug: disconnect clears queue and scan, conflict retains scan, reattach restores both')

    snapshot = json.loads(http(web, 'GET', '/api/state')[2])
    assert snapshot['printer']['connected'] and snapshot['scan']['scanner'], snapshot
    for i, (port, path, fmt) in enumerate(((web, '/ipp/queues/1', 'image/pwg-raster'),
                                          (air, '/ipp/print', 'image/urf')), 1):
        code, caps = ipp(port, 0x000b, path=path)
        assert code == 0 and b'Canon G3010 series' in caps and b'RS600' in caps, (code, caps[:2200])
        assert b'\x22\x00\x0fcolor-supported\x00\x01\x01' in caps
        assert ipp(port, 2, two_page_gray_a4(fmt, 300), path=path, doc_format=fmt)[0] >= 0x0400
        rejected = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert rejected['diagnostic']['bytes_out'] == 0, rejected
        doc = two_page_gray_a4(fmt)
        code, _ = ipp(port, 2, doc, path=path, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert code == 0 and (job['state'], job['pages']) == ('completed', 2), (code, job)
        assert job['diagnostic']['bytes_out'] > 10000, job
        wait_for(f"QEMU_JOB bytes={job['diagnostic']['bytes_out']} ", 5, occurrences=i)
        print(f'PASS G3810 {path}: two 600 dpi pages')
        if fmt == 'image/urf':
            for partial, missing_page in ((two_page_gray_a4(fmt, omit_second=True), True), (doc[:-1], False)):
                before = wait_for('QEMU_JOB bytes=', 2).count('QEMU_JOB bytes=')
                code, _ = ipp(port, 2, partial, path=path, doc_format=fmt)
                rejected = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
                diag = rejected['diagnostic']
                assert code >= 0x0400 and rejected['state'] == 'aborted' and diag['result'] == 'read-error', (code, rejected)
                assert (diag['bytes_out'] == 0) == missing_page, rejected
                wait_for(f"QEMU_JOB bytes={diag['bytes_out']} ", 5)
                wait_for('QEMU_JOB bytes=', 5, occurrences=before+1)
            code, _ = ipp(port, 2, doc, path=path, doc_format=fmt)
            job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
            assert code == 0 and (job['state'], job['pages']) == ('completed', 2), (code, job)
            print('PASS G3810: missing page / truncated URF rejected; next job completed')
    payload = b'OnePrint synthetic RAW G3810\x00\xff'
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.sendall(payload)
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    log = wait_for(f'QEMU_RAW bytes={len(payload)} crc32={zlib.crc32(payload):08x} abort=0', 10)
    assert 'QEMU_RAW' in log
    status, headers, jpeg = http(web, 'GET', '/scan/stream.jpg?paper=card&dpi=150')
    assert status == 200 and headers['Content-Type'] == 'image/jpeg', (status, headers)
    assert jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9')
    st = json.loads(http(web, 'GET', '/scan/status')[2])
    assert st['state'] == 'done' and st['lines'] == st['height'] > 0, st
    status, _, cap = http(web, 'GET', '/eSCL/ScannerCapabilities')
    assert status == 200 and b'Canon G3010 series' in cap, cap
    settings = b'<ScanSettings><XResolution>75</XResolution><Width>384</Width><Height>256</Height></ScanSettings>'
    status, headers, reply = http(web, 'POST', '/eSCL/ScanJobs', settings)
    assert status == 201, (status, reply)
    status, _, jpeg = http(web, 'GET', headers['Location'] + '/NextDocument')
    assert status == 200 and jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9')
    log = wait_for('QEMU_SCAN violations=0', 5, occurrences=2)
    assert log.count('QEMU_SCAN violations=0') == 2 and not re.search(r'QEMU_SCAN violations=[1-9]', log), log[-2000:]
    print('PASS G3810: IVEC print, web/eSCL JPEG, RAW passthrough unchanged')


def check_hp126(raw, air, web, wait_for, fixture):
    wait_for('QEMU_DRIVER_PROBE hp-laserjet-m125-m126 653411 '
             '19970d41678d621e359eb9b815db24c9e293f096557ef927474112b5e12eb167', 5)
    diag = json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])
    assert (diag['claimed'], diag['vid'], diag['pid'], diag['driver']) == (
        True, 0x03f0, 0x222a, 'hp-laserjet-m125-m126'), diag
    assert not json.loads(http(web, 'GET', '/scan/status')[2])['scanner']
    ref = fixture.read_bytes()
    crc = zlib.crc32(ref)
    routes = ((web, '/ipp/queues/1', 'image/pwg-raster'), (air, '/ipp/print', 'image/urf'))
    for i, (port, path, fmt) in enumerate(routes, 1):
        code, caps = ipp(port, 0x000b, path=path)
        assert code == 0 and b'HP LaserJet Pro MFP M125/M126' in caps and b'RS600' in caps and b'RS300' not in caps
        assert b'\x22\x00\x0fcolor-supported\x00\x01\x00' in caps
        for doc, mime in ((two_page_gray_a4(fmt, 300), fmt), (b'\xff\xd8\xff\xd9', 'image/jpeg')):
            code, _ = ipp(port, 2, doc, path=path, doc_format=mime)
            assert code >= 0x0400, (code, mime)
            if mime == fmt:
                job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
                assert job['state'] == 'aborted' and job['diagnostic']['bytes_out'] == 0, job
        doc = two_page_gray_a4(fmt)
        code, _ = ipp(port, 2, doc, path=path, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert code == 0 and (job['state'], job['pages'], job['bytes']) == ('completed', 2, len(doc)), (code, job)
        assert job['diagnostic']['bytes_out'] == len(ref) and job['diagnostic']['driver_end_ok'], job
        wait_for(f'QEMU_JOB bytes={len(ref)} crc32={crc:08x} ok=1', 10, occurrences=i)
        print(f'PASS HP M126 {path}: two monochrome 600 dpi {fmt} pages, {len(ref)} bytes PCLmS CRC {crc:08x}')
    with socket.create_connection(('127.0.0.1', raw), timeout=20) as client:
        client.sendall(ref)
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    log = wait_for(f'QEMU_RAW bytes={len(ref)} crc32={crc:08x} abort=0', 10)
    assert log.count(f'QEMU_JOB bytes={len(ref)} crc32={crc:08x} ok=1') == 2
    print('PASS HP M126 RAW 9100: driver stream forwarded unchanged')


def check_hp154(air, web, wait_for):
    diag = json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])
    assert (diag['claimed'], diag['vid'], diag['pid'], diag['driver']) == (
        True, 0x03f0, 0xae2a, 'hp-color-laserjet-m153-m154'), diag
    assert not json.loads(http(web, 'GET', '/scan/status')[2])['scanner']
    width, height = 4960, 7016
    fmt = 'image/urf'
    def urf(dpi, w, h):
        def rows(n, row):
            whole, tail = divmod(n, 256)
            return (b'\xff' + row) * whole + (bytes([tail - 1]) + row if tail else b'')
        def run(n, rgb):
            whole, tail = divmod(n, 128)
            return (b'\x7f' + rgb) * whole + (bytes([tail - 1]) + rgb if tail else b'')
        stripe = run(300, b'\xff\xff\xff') + run(240, b'\xfa\20\10') + b'\x80'
        return (b'UNIRAST\0' + struct.pack('!I', 1) + bytes([24, 1]) + bytes(10)
                + struct.pack('!III', w, h, dpi) + bytes(8) + rows(300, b'\x80')
                + rows(60, stripe) + rows(h - 360, b'\x80'))

    for port, path in ((web, '/ipp/queues/1'), (air, '/ipp/print')):
        code, caps = ipp(port, 0x000b, path=path)
        assert code == 0 and b'HP Color LaserJet M153-M154' in caps and b'RS600' in caps and b'RS300' not in caps
        assert b'\x22\x00\x0fcolor-supported\x00\x01\x01' in caps
        code, _ = ipp(port, 2, urf(300, 2480, 3508), path=path, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert code != 0 and job['state'] == 'aborted' and job['diagnostic']['bytes_out'] == 0, (code, job)
        doc = urf(600, width, height)
        code, _ = ipp(port, 2, doc, path=path, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert code == 0 and (job['state'], job['pages'], job['bytes']) == ('completed', 1, len(doc)), (code, job)
        assert job['diagnostic']['bytes_out'] > 0, job
        wait_for(f"QEMU_JOB bytes={job['diagnostic']['bytes_out']} ", 5)
        print(f'PASS HP M154 {path}: color-capable 600 dpi, RGB URF job completes; no 300 dpi fallback')


def check_ml1915(raw, air, web, wait_for, fixture):
    from ml1915_qpdl_verify import inspect

    diag = json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])
    assert (diag['claimed'], diag['vid'], diag['pid'], diag['driver']) == (True, 0x04e8, 0x3297, 'samsung-ml191x-252x'), diag
    wait_for('QEMU_ML1915 family class ID selected samsung-ml191x-252x; shared VID/PID fallback', 5)
    assert not json.loads(http(web, 'GET', '/scan/status')[2])['scanner']
    print('PASS synthetic Samsung family IEEE ID, product and VID/PID fallback; no scanner')
    for port, path, fmt in ((web, '/ipp/queues/1', 'image/pwg-raster'), (air, '/ipp/print', 'image/urf')):
        code, attrs = ipp(port, 0x000b, path=path)
        assert code == 0 and b'Samsung ML-191x / ML-252x' in attrs and b'RS600' in attrs and b'RS300' not in attrs
        doc = two_page_gray_a4(fmt, 300)
        code, _ = ipp(port, 2, doc, path=path, doc_format=fmt)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        assert code != 0 and job['state'] == 'aborted' and job['pages'] == 0, (code, job)
        assert job['diagnostic']['bytes_out'] == 0, job
        print(f'PASS ML-1915 {path}: advertises RS600 and refuses 300 dpi without any printer data')
    if fixture:
        capture = fixture.read_bytes()
        inspect(capture, model=True)
        with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
            client.sendall(capture)
            client.shutdown(socket.SHUT_WR)
            assert client.recv(1) == b''
        wait_for(f'QEMU_RAW bytes={len(capture)} crc32={zlib.crc32(capture):08x} abort=0', 10)
        print('PASS RAW 9100: native 600 dpi fixture reaches the synthetic USB sink unchanged')


def check_lbp3000(raw, air, web, wait_for, output=None, decoder=None):
    diag = json.loads(http(web, 'GET', '/api/usb-diagnostics')[2])
    assert (diag['vid'], diag['pid'], diag['driver']) == (0x04a9, 0x266a, 'canon-capt-lbp3000'), diag
    path = '/ipp/queues/1'  # the USB queue selected by the workbench
    code, attrs = ipp(web, 0x000b, path=path)
    assert code == 0 and b'Canon LBP3000 / CAPT' in attrs

    def submit(port, doc, route=path):
        code, _ = ipp(port, 2, doc, path=route)
        job = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs'][0]
        return code, job, job['diagnostic']

    doc = two_page_gray_a4('image/urf')  # reused synthetic A4, two 600 dpi gray pages
    assert http(web, 'POST', '/test/capt-capture', b'')[0] == 204
    code, job, d = submit(web, doc)
    assert code == 0 and (job['state'], job['pages'], job['bytes']) == ('completed', 2, len(doc)), job
    assert d['result'] == 'complete' and d['driver_end_ok'] and d['bytes_out'] == 44016, d
    marker = 'QEMU_JOB bytes=44016 crc32=51081dc4 ok=1'
    pattern = r'QEMU_CAPT ipp last=e0a9 setup=1 fired=2 ended=1 reads=[1-9]\d* pending=0 errors=0'
    log = wait_for(marker, 5)
    assert re.search(pattern, log), log[-3000:]
    good = re.findall(r'QEMU_JOB bytes=(\d+) crc32=([0-9a-f]+) ok=1', log)[-1]
    assert good == (str(d['bytes_out']), '51081dc4'), (good, d)
    print(f'PASS LBP3000 web USB queue: two 600 dpi pages, {good[0]} CAPT bytes, CRC {good[1]}')

    def extract_capture(text):
        lines = re.findall(r'QEMU_CAPT_CAPTURE ([a-z0-9]+)\s*$', text, re.M)
        start = len(lines) - 1 - lines[::-1].index('begin')
        assert lines[-1] == 'end' and all(re.fullmatch(r'[0-9a-f]+', x) for x in lines[start + 1:-1])
        return bytes.fromhex(''.join(lines[start + 1:-1]))

    capture = extract_capture(log)
    assert (len(capture), f'{zlib.crc32(capture):08x}') == (int(good[0]), good[1])
    from lbp3000_raster_verify import pages, verify_controls
    verify_controls(capture)
    assert len(list(pages(capture))) == 2
    print('PASS LBP3000 control sequence, page numbers and printer job ID')
    if decoder:
        from lbp3000_raster_verify import verify
        for page, digest in enumerate(verify(capture, decoder), 1):
            print(f'PASS independent LBP3000 raster page {page}: exact pixels, SHA256 {digest}')
    if output:
        output.write_bytes(capture)

    code, job, d = submit(web, urf_page(8))
    assert code == 0 and (job['state'], job['pages'], d['dpi']) == ('completed', 1, 300), (code, job)
    assert d['driver_end_ok'] and d['bytes_out'] > 0 and not d['write_failed'], d
    wait_for('QEMU_CAPT ipp last=e0a9 setup=1 fired=1 ended=1', 5)
    print('PASS LBP3000 accepts 300 dpi via fit rendering')

    assert http(web, 'POST', '/test/capt-no-ident', b'')[0] == 204
    code, job, d = submit(web, doc)
    assert code == 0x0500 and job['state'] == 'aborted' and job['pages'] == 0, (code, job)
    assert d['result'] == 'driver-error' and d['bytes_out'] == 4 and not d['write_failed'], d
    wait_for('QEMU_CAPT ipp last=a1a1 setup=0 fired=0 ended=0 reads=1 pending=0 errors=0', 5)
    print('PASS LBP3000 no IDENT reply: aborted after four CAPT bytes, zero pages')

    # Short XSTATUS (< 36 bytes) now switches the driver to ACK-only mode instead of aborting.
    assert http(web, 'POST', '/test/capt-short-xstatus', b'')[0] == 204
    code, job, d = submit(web, doc)
    assert code == 0 and (job['state'], job['pages']) == ('completed', 2), (code, job)
    assert d['driver_end_ok'] and d['bytes_out'] == 44376 and not d['write_failed'], d
    wait_for('QEMU_CAPT ipp last=e0a9 setup=1 fired=2 ended=1 reads=243 pending=0 errors=0', 5)
    print('PASS LBP3000 short XSTATUS reply: switched to ACK-only mode instead of aborting')

    # Short job ID (< 4 payload bytes) aborts immediately on the first A2A0 attempt.
    assert http(web, 'POST', '/test/capt-short-job-id', b'')[0] == 204
    code, job, d = submit(web, doc)
    assert code == 0x0500 and job['state'] == 'aborted' and job['pages'] == 0, (code, job)
    assert d['result'] == 'driver-error' and d['bytes_out'] == 28 and not d['write_failed'], d
    log = wait_for('QEMU_CAPT ipp last=a2a0 setup=0 fired=0 ended=0 reads=7 pending=0 errors=0', 5)
    assert 'A2A0 reply missing job ID (2 payload bytes)' in log
    print('PASS LBP3000 A2A0 reply missing job ID (2 payload bytes): aborted before job setup or raster')

    # Rejected A2A0 reservation (status 0x80) retries once after capt_go_online(j, false)
    # before aborting, so reads and bytes_out exceed the pre-port single-attempt values.
    assert http(web, 'POST', '/test/capt-reject-reserve', b'')[0] == 204
    code, job, d = submit(web, doc)
    assert code == 0x0500 and job['state'] == 'aborted' and job['pages'] == 0, (code, job)
    assert d['result'] == 'driver-error' and d['bytes_out'] == 88 and not d['write_failed'], d
    log = wait_for('QEMU_CAPT ipp last=a2a0 setup=0 fired=0 ended=0 reads=20 pending=0 errors=0', 5)
    assert log.count('A2A0 reservation rejected (status 0x80)') == 2
    print('PASS LBP3000 A2A0 reservation rejected (status 0x80): retried once then aborted')

    # Wait for the split IDENT while TCP is still writable. Then pipeline two
    # queries in the same send and half-close before reading their replies.
    def receive(client, size):
        data = bytearray()
        while len(data) < size:
            part = client.recv(size - len(data))
            assert part, ('early EOF', len(data), size)
            data.extend(part)
        return bytes(data)

    ident = bytes.fromhex('a1 a1 04 00')
    query = bytes.fromhex('a0 e0 04 00 a8 a0 04 00')
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.sendall(ident[:1])
        wait_for('QEMU_RAW begin', 5)
        client.sendall(ident[1:])
        assert receive(client, 14) == bytes.fromhex('a1 a1 0e 00') + bytes(10)
        client.sendall(query)
        client.shutdown(socket.SHUT_WR)
        assert receive(client, 6) == bytes.fromhex('a0 e0 06 00 30 00')
        extended = receive(client, 42)
        assert extended[:6] == bytes.fromhex('a8 a0 2a 00 30 00')
        assert all(extended[i:i+2] == b'\x07\0' for i in (18, 22, 24, 38))
        assert client.recv(16) == b''
    wait_for('QEMU_CAPT raw last=a0a8 setup=0 fired=0 ended=0 reads=5 pending=0 errors=0', 5)
    wait_for(f'QEMU_RAW bytes=12 crc32={zlib.crc32(ident + query):08x} abort=0', 5)
    print('PASS RAW 9100 split IDENT before EOF, basic and extended status after half-close')

    assert http(web, 'POST', '/test/capt-no-ident', b'')[0] == 204
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.sendall(ident)
        try:
            assert client.recv(16) == b'', 'unexpected synthetic acknowledgement'
        except ConnectionResetError:
            pass
    wait_for(f'QEMU_RAW bytes=4 crc32={zlib.crc32(ident):08x} abort=1', 5)
    print('PASS RAW 9100 missing IDENT aborts without a fake reply')

    # Reuse the independently checked raster, acting as a synchronous CAPT client.
    from lbp3000_raster_verify import packets
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        for cmd, data in packets(capture):
            client.sendall(struct.pack('<HH', cmd, len(data) + 4) + data)
            if cmd in (0xd0a9, 0xc0a0, 0xc0a4):
                continue
            opcode, size = struct.unpack('<HH', receive(client, 4))
            assert opcode == cmd and size == {0xa1a1: 14, 0xa2a0: 8, 0xa0a8: 42}.get(cmd, 6)
            payload = receive(client, size - 4)
            if cmd == 0xa2a0:
                assert payload == bytes.fromhex('00 00 34 12')
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    log = wait_for('QEMU_RAW bytes=44016 crc32=51081dc4 abort=0', 5)
    assert re.search(pattern.replace('ipp', 'raw'), log)
    print('PASS RAW 9100 two-page CAPT exchange, both FIRE commands and JOB_END acknowledged')

    # Verify a subsequent network IPP job recovers, with the same CAPT output.
    assert http(web, 'POST', '/test/capt-capture', b'')[0] == 204
    code, job, d = submit(air, doc, '/ipp/print')
    assert code == 0 and job['state'] == 'completed' and job['pages'] == 2, (code, job)
    log = wait_for(marker, 5, occurrences=2)
    assert len(re.findall(pattern, log)) == 3 and log.count(marker) == 2
    assert extract_capture(log) == capture
    print('PASS LBP3000 IPP after rejected jobs and RAW probe: identical CAPT bytes/CRC')


def verify_hp1020_pixels(capture, decoder):
    from zjstream_inspect import inspect

    images = []
    inspect(capture, images.append)
    assert len(images) == 2
    with tempfile.TemporaryDirectory(prefix='oneprint-jbig-') as tmp:
        source, dest = Path(tmp) / 'page.jbg', Path(tmp) / 'page.pbm'
        for n, (image, x) in enumerate(zip(images, (200, 1000)), 1):
            source.write_bytes(image)
            subprocess.run([str(decoder), str(source), str(dest)], check=True)
            pbm = dest.read_bytes()
            header = re.match(rb'P4\s+4992\s+7016\r?\n', pbm)
            assert header, pbm[:32]
            stride = 4992 // 8
            white = bytes(stride)
            row = bytearray(stride)
            for dot in range(x, x + 320):
                row[dot // 8] |= 0x80 >> (dot % 8)
            expected = white * 246 + bytes(row) * 140 + white * (7016 - 386)
            assert pbm[header.end():] == expected, f'HP 1020 page {n} raster differs from input'
            print(f'PASS HP 1020 page {n}: independent JBIG decode, 44800 black pixels, zero differences')


def test(raw, air, web, wait_for, check_timeout, expected_prn, model, language):
    # The read-only diagnostics must not start a USB action. The emulator
    # populates a synthetic history larger than the ring before serving HTTP.
    url = '/api/usb-diagnostics'
    code, headers, raw_diag = http(web, 'GET', url)
    assert code == 200 and headers.get('Cache-Control') == 'no-store'
    diag = json.loads(raw_diag)
    assert set(diag) == {'capacity', 'overwritten', 'claimed', 'vid', 'pid', 'driver', 'events'}
    history = diag['events']
    assert len(history) == diag['capacity'] == 32 and diag['overwritten'] > 0
    assert diag['claimed'] and diag['driver'] and history[0]['kind'] == 'driver'
    assert (history[0]['a'], history[0]['b'], history[0]['label']) == (diag['vid'], diag['pid'], diag['driver'])
    assert 'detach' in [e['kind'] for e in history] and any(e['kind']=='driver' and not e['label'] for e in history)
    assert all(set(e) == {'kind', 's', 'a', 'b', 'label'} for e in history)
    assert http(web, 'POST', url, b'')[0] == 405 and http(web, 'GET', url)[2] == raw_diag
    assert http(web, 'GET', '/usb-diagnostics.html')[0] == 200
    print('PASS read-only USB diagnostics: UI, bounded history, driver, detach, POST rejected')
    status, headers, raw_state = http(web, 'GET', '/api/state')
    assert status == 200 and headers.get('Cache-Control') == 'no-store'
    snapshot = json.loads(raw_state)
    assert snapshot['printer']['connected'] is True and snapshot['scan']['scanner'] is True
    print('PASS HTTP state snapshot for polling fallback')
    status, attrs = ipp(air, 0x000b)
    assert status == 0 and b'image/urf' in attrs, status
    if expected_prn is not None:
        assert model in attrs and b'monochrome' in attrs and b'SRGB24' not in attrs
    elif model is not None:
        assert model in attrs and b'SRGB24' in attrs

    status, _, cap = http(web, 'GET', '/eSCL/ScannerCapabilities')
    if expected_prn is None:
        assert status == 200 and b'ScannerCapabilities' in cap, status
    else:
        assert status == 503 and b'use the web scanner' in cap, (status, cap)
    settings = b'''<scan:ScanSettings xmlns:scan="http://schemas.hp.com/imaging/escl/2011/05/03">
      <scan:XResolution>75</scan:XResolution><scan:Width>384</scan:Width><scan:Height>256</scan:Height>
    </scan:ScanSettings>'''
    status, headers, body = http(web, 'POST', '/eSCL/ScanJobs', settings)
    if expected_prn is None:
        assert status == 201, (status, body)
        path = headers['Location'] + '/NextDocument'
    else:
        assert status == 503 and b'use the web scanner' in body, (status, body)

    doc = urf_page(24 if model is not None and expected_prn is None else 8)

    def until_state(part, predicate, timeout=10):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            st = json.loads(http(web, 'GET', '/api/state')[2])[part]
            if predicate(st):
                return st
            time.sleep(0.08)
        raise AssertionError(f'{part} did not reach expected state: {st}')

    def wait_print():
        return until_state('printer', lambda s: s['active'] and any(
            j['id'] == s['active'] and j['reason'] == 'resources-are-not-ready' for j in s['jobs']))['active']

    def raw_http_ipp(sock, framing, body):
        sock.sendall((f'POST /ipp/print HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n'
                      f'Content-Type: application/ipp\r\n{framing}\r\n\r\n').encode() + body)

    def read_ipp_reply(sock):
        with HTTPResponse(sock) as response:
            response.begin()
            assert response.status == 200
            reply = response.read()
            return struct.unpack_from('!H', reply, 2)[0], reply

    # A TCP probe must not open an actual USB job.
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    payload = bytes(range(256)) * 171 + b'\x00\xff\x15'
    scan_path = '/scan/stream.jpg?paper=card&dpi=150'
    with ThreadPoolExecutor(max_workers=2) as tasks:
        with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
            client.sendall(payload[:4099])
            wait_for('QEMU_RAW begin', 10)
            # Queue and cancel without releasing the USB owner or starting a scan.
            canceled = tasks.submit(http, web, 'GET', scan_path)
            until_state('scan', lambda s: s['state'] == 'waiting')
            assert http(web, 'POST', '/scan/cancel', b'')[0] == 200
            code, _, body = canceled.result(timeout=8)
            assert code == 503 and b'Queued scan canceled' in body, (code, body)
            if expected_prn is None:
                code, h, _ = http(web, 'POST', '/eSCL/ScanJobs', settings)
                assert code == 201
                location = h['Location']
                canceled = tasks.submit(http, web, 'GET', location + '/NextDocument')
                until_state('scan', lambda s: s['state'] == 'waiting')
                assert http(web, 'DELETE', location)[0] == 200
                code, _, body = canceled.result(timeout=8)
                assert code == 503 and b'Queued scan canceled' in body, (code, body)
                assert http(web, 'GET', location + '/NextDocument')[0] == 404
            canceled_print = tasks.submit(ipp, air, 2, doc)
            p = until_state('printer', lambda s: s['active'] and any(j['state'] == 'pending' and j['reason'] == 'resources-are-not-ready' for j in s['jobs']))
            assert ipp(air, 8, job_id=p['active'])[0] == 0
            code, attrs = canceled_print.result(timeout=8)
            assert code == 0 and b'\x23\x00\x09job-state\x00\x04\x00\x00\x00\x07' in attrs
            # Give both a clean EOF and a reset after queue admission, but
            # before the declared body is complete. Neither may block IPP
            # until RAW finishes or cause a partial page to reach the backend.
            for reset in (False, True):
                with socket.create_connection(('127.0.0.1', air), timeout=6) as abandoned:
                    prefix = ipp_request(2, doc[:8])
                    raw_http_ipp(abandoned, f'Content-Length: {len(prefix) + 2048}', prefix)
                    job = wait_print()
                    if reset:
                        linger = struct.pack('hh' if os.name == 'nt' else 'ii', 1, 0)
                        abandoned.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, linger)
                        abandoned.close()
                    else:
                        # Supply a little more data after parsing, still short
                        # of Content-Length, to exercise buffered EOF detection.
                        abandoned.sendall(doc[8:24])
                        abandoned.shutdown(socket.SHUT_WR)
                        assert read_ipp_reply(abandoned)[0] == 0x0400
                    until_state('printer', lambda s: not s['active'] and any(
                        j['id'] == job and j['state'] == 'aborted' and j['diagnostic']['result'] == 'read-error' for j in s['jobs']), 5)
            print('PASS IPP wait: incomplete upload FIN/reset frees the slot while RAW stays active')
            # The next request may reuse the waiting slot. It must run before
            # the later IPP request, and neither may finish until RAW ends.
            scan = tasks.submit(http, web, 'GET', scan_path)
            until_state('scan', lambda s: s['state'] == 'waiting')
            # A complete chunked upload that half-closes must stay queued
            # and print cleanly; a FIN is not in itself a cancellation.
            with socket.create_connection(('127.0.0.1', air), timeout=25) as printing:
                job_body = ipp_request(2, doc)
                chunks = [job_body[:40], job_body[40:]]
                wire = b''.join(f'{len(chunk):x}\r\n'.encode() + chunk + b'\r\n' for chunk in chunks)
                raw_http_ipp(printing, 'Transfer-Encoding: chunked', wire + b'0\r\n\r\n')
                printing.shutdown(socket.SHUT_WR)
                job = wait_print()
                assert not scan.done()
                time.sleep(0.2)
                until_state('printer', lambda s: s['active'] == job, 2)
                client.sendall(payload[4099:])
                client.shutdown(socket.SHUT_WR)
                assert client.recv(1) == b''
                status, attrs = read_ipp_reply(printing)
        scan_status, headers, jpeg = scan.result(timeout=25)
        assert scan_status == 200 and jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9'), (scan_status, len(jpeg))
    log = wait_for(f'QEMU_RAW bytes={len(payload)} crc32={zlib.crc32(payload):08x} abort=0', 10)
    assert log.count('QEMU_RAW begin') == 1, 'empty probe must not acquire the backend'
    assert re.search(r'QEMU_RAW bytes=.*?QEMU_(?:BROTHER_)?SCAN violations=0.*?QEMU_JOB bytes=', log, re.S), log[-2000:]
    print('PASS native USB FIFO: RAW -> scan -> IPP; waiting scan and IPP cancel leave RAW intact')

    assert status == 0, f'IPP Print-Job returned {status:#06x}'
    assert b'\x23\x00\x09job-state\x00\x04\x00\x00\x00\x09' in attrs, 'missing completed job-state'
    wait_for('QEMU_JOB bytes=', 10)
    print('PASS AirPrint/IPP: get attributes and print a URF page after RAW releases the device')

    if expected_prn is None:
        status, headers, jpeg = http(web, 'GET', path)
        assert status == 200 and headers.get('Content-Type') == 'image/jpeg', (status, headers)
        assert jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9'), len(jpeg)
        assert http(web, 'GET', path)[0] == 404, 'the eSCL page must be returned only once'
        wait_for('QEMU_SCAN violations=0', 10)
        print(f'PASS AirScan/eSCL: discovered capabilities and received one {len(jpeg)}-byte JPEG')
        check_escl_error(web, settings)
        check_missing_start_reply(web)
        errors = [e for e in json.loads(http(web, 'GET', url)[2])['events'] if e['kind']=='scan_failed']
        assert errors and errors[0]['label']=='StartJob' and errors[0]['b']==0x88, errors
        print('PASS USB diagnostic history retains scan failure stage and endpoint')
        status, headers, jpeg = http(web, 'GET', '/scan/stream.jpg?paper=card&dpi=150')
        assert status == 200 and headers['Content-Type'] == 'image/jpeg', (status, headers)
        assert jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9')
        assert b'\xff\xc0\x00\x11\x08' + struct.pack('!HH', 425, 600) in jpeg
        diag = json.loads(http(web, 'GET', '/scan/status')[2])
        assert diag['state'] == 'done' and diag['phase'] == 'EndJob' and diag['lines'] == 425, diag
        assert diag['usb_ep'] == 0 and diag['reconnect_usb'] is False, diag  # emulated transport
        print(f'PASS Canon web scan: streamed {len(jpeg)}-byte JPEG')
        if model is None:  # normal Canon QEMU profile; provisioning tests have different scope
            check_scan_disconnect(web, wait_for)
            check_full_page_scans(web, wait_for)
            check_raster_600(air, web, wait_for)
    else:
        expected = expected_prn.read_bytes()
        wait_for(f'QEMU_JOB bytes={len(expected)} crc32={zlib.crc32(expected):08x} ok=1', 10)
        print(f'PASS {model.decode()}: IPP monochrome, {language} matches native build; Brother is web-scan only')
        check_web_scan(web, wait_for)

    if check_timeout:
        stalled = b'raw job with no EOF'
        with socket.create_connection(('127.0.0.1', raw), timeout=45) as client:
            client.sendall(stalled)
            wait_for(f'QEMU_RAW bytes={len(stalled)} crc32={zlib.crc32(stalled):08x} abort=1', 45)
            try:
                assert client.recv(1) == b''
            except ConnectionResetError:
                pass
        with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
            client.sendall(b'next')
            client.shutdown(socket.SHUT_WR)
            assert client.recv(1) == b''
        wait_for(f'QEMU_RAW bytes=4 crc32={zlib.crc32(b"next"):08x} abort=0', 10)
        print('PASS RAW 9100: idle timeout aborts the incomplete job and the next job succeeds')


def test_wifi_picker(web, ap, page):
    assert b'id="ssid-picker"' in page and b'id="wifi-modal"' in page
    assert page.count(b'name="ssid"') == 1 and b'location.reload()' not in page
    assert b'QEMU & WiFi' not in page and b'Cafe <Guest>' not in page
    token = re.search(rb'name=token value=([a-f0-9]{32})', page).group(1).decode()
    ctype = 'application/x-www-form-urlencoded'

    def result():
        until = time.monotonic() + 12
        while time.monotonic() < until:
            code, _, body = http(web, 'GET', '/scan-status', host=ap)
            assert code == 200, code
            data = json.loads(body)
            if data['state'] in ('ready', 'error'):
                return data
            assert data['state'] in ('pending', 'busy') and data['networks'] == []
            time.sleep(.15)
        raise AssertionError('scan timed out')

    def refresh(csrf=token, host=ap):
        return http(web, 'POST', '/rescan', urlencode({'token': csrf}), ctype, host,
                    {'Accept': 'application/json'})[0]

    assert result() == {'state': 'ready', 'networks': []}
    assert refresh('0' * 32) == 403 and refresh(host='not-the-ap.example') == 403
    assert refresh() == 202
    first = result()
    assert first == {'state': 'ready', 'networks': [
        {'ssid': 'QEMU & WiFi', 'rssi': -42, 'secure': True},
        {'ssid': 'Cafe <Guest>', 'rssi': -71, 'secure': False},
        {'ssid': 'Studio "2F"', 'rssi': -80, 'secure': True},
    ]}, first
    assert result() == first
    for expected in [{'state':'ready','networks':[]}, {'state':'error','networks':[]}, first]:
        time.sleep(5.1)
        assert refresh() == 202
        assert result() == expected
    print('PASS Wi-Fi picker: on-demand scan, cached results, sorting, escaping, retry and CSRF')
    return token, first['networks'][0]['ssid']


def test_setup(portal, web, air, wait_for, access, mac_acl=False):
    print_mode = "静态 IPv4".encode()
    actual_ip = b'192.168.4.50'
    lan_web, web = web, portal
    ap = '192.168.4.1'
    log = wait_for('QEMU_SETUP ready', 120)
    assert 'QEMU_SELFTEST ipp ready' not in log
    assert 'QEMU_SETUP static -> DHCP reacquired address' in log
    assert 'QEMU_SETUP loaded legacy credentials with DHCP and default names' in log
    assert 'QEMU_SETUP one-shot request consumed' in log
    wrong_host, _, denied = http(web, 'GET', '/', host='not-the-ap.example')
    assert wrong_host == 403 and ap.encode() in denied
    status, headers, page = http(web, 'GET', '/', host=ap)
    assert status == 200, (status, page[:100])
    assert headers.get('Cache-Control') == 'no-store'
    assert re.search(rb'lang=(?:"zh-CN"|zh-CN)(?:[ >])', page)
    assert print_mode in page and b'href=/network' in page
    assert b'<option value=dhcp selected>' in page and page.endswith(b'</html>')
    assert b'href=/manage' in page
    assert http(web, 'GET', '/manual', host=ap)[2].count(b'<input id=ssid') == 1
    assert http(web, 'GET', '/manual', host='not-the-ap.example')[0] == 403
    token, selected_ssid = test_wifi_picker(web, ap, page)
    ctype = 'application/x-www-form-urlencoded'
    assert http(web, 'GET', '/manage', host='not-the-ap.example')[0] == 403
    status, headers, manager = http(web, 'GET', '/manage', host=ap)
    assert status == 200 and headers.get('Cache-Control') == 'no-store'
    assert b'name=current' in manager and b'name=replacement' in manager and b'12345678' not in manager
    assert re.search(rb'name=token value=([a-f0-9]{32})', manager).group(1).decode() == token

    def change(current, new, confirmation=None, csrf=token, host=ap, media=ctype):
        body = urlencode({'current': current, 'replacement': new,
                          'confirm': new if confirmation is None else confirmation, 'token': csrf})
        status, _, response = http(web, 'POST', '/manage', body, media, host)
        assert (not current or current.encode() not in response) and new.encode() not in response
        return status

    assert change('12345678', 'another&pass', host='not-the-ap.example') == 403
    assert change('12345678', 'another&pass', csrf='00' * 16) == 400
    assert change('12345678', 'another&pass', media='text/plain') == 415
    assert change('12345678', 'another&pass', 'notthesame') == 400
    assert change('wrong-key', 'another&pass') == 403
    assert change('', 'another&pass') == 200
    assert change('12345678', 'qemu-final') == 403
    assert change('another&pass', 'qemu-final') == 200
    print('PASS hotspot management: current key, confirmation, CSRF, encoding, NVS save/read')

    assert b'href=/access' in page
    assert http(web, 'GET', '/access', host='not-the-ap.example')[0] == 403
    status, headers, access_page = http(web, 'GET', '/access', host=ap)
    assert status == 200 and headers.get('Cache-Control') == 'no-store'
    assert b'<select name=enabled><option value=0 selected>' in access_page
    assert b'name=ip11' in access_page and b'action=/resume' in access_page

    def save_access(rows=(), enabled=True, host=ap, **changes):
        form = {'token': token, 'enabled': int(enabled)}
        for i in range(12):
            ip, name, printing, scanning = rows[i] if i < len(rows) else ('', '', 0, 0)
            form.update({f'ip{i}': ip, f'name{i}': name, f'print{i}': printing, f'scan{i}': scanning})
        return http(web, 'POST', '/access', urlencode(form | changes), ctype, host)

    # QEMU's user-mode network forwards loopback clients as its virtual gateway.
    peer = '192.168.4.2'
    device = [(peer, 'iPhone & "电脑"', 1, 1)]
    assert save_access(device, host='not-the-ap.example')[0] == 403
    assert save_access(device, token='0' * 32)[0] == 400
    assert save_access()[0] == 400
    assert save_access(device, print0=2)[0] == 400
    assert save_access(device, scan0=0, print0=0)[0] == 400
    assert save_access(device, ip0='192.168.004.2')[0] == 400
    assert save_access(device, ip0='224.0.0.1')[0] == 400
    for invalid in ('00:00:00:00:00:00', 'FF:FF:FF:FF:FF:FF', '01:00:5E:00:00:01', '02:12-34:56:78:90', '02:12:34:56:78:9G'):
        assert save_access(device, ip0=invalid)[0] == 400, invalid
    mac = '02:12:34:56:78:9A'
    assert save_access([(mac, 'One', 1, 0), (mac.lower().replace(':', '-'), 'Two', 0, 1)])[0] == 400
    assert save_access(device + [(mac.lower().replace(':', '-'), 'Second', 0, 1)], enabled=False)[0] == 200
    assert ('value="' + mac + '"').encode() in http(web, 'GET', '/access', host=ap)[2]
    for invalid in ('fe80::1 trailing', 'fe80::12345', 'fe80::1::2', 'fe80::1%zone', '::ffff:192.168.004.2'):
        assert save_access(device, ip0=invalid)[0] == 400, invalid
    assert save_access(device, name0='bad\x00name')[0] == 400
    assert save_access(device + [(f'::ffff:{peer}', 'Duplicate mapped IP', 0, 1)])[0] == 400
    assert http(web, 'POST', '/access', 'x' * 4097, ctype, ap)[0] == 413
    many = [(f'2001:db8:abcd:ef00:1000:2000:3000:{i}', '测' * 15 + 'AB', 1, 1) for i in range(1, 13)]
    assert save_access(many, enabled=False)[0] == 200
    rule = [(peer if access != 'deny' else '192.168.4.77', device[0][1], int(access != 'scan'), int(access != 'print'))]
    if access == 'print':
        rule.append(('2001:db8::21', 'IPv6 scanner', 0, 1))
    if mac_acl:
        rule.append((mac, 'Persisted MAC', 0, 1))
    code, _, saved = save_access(rule, enabled=access != 'off')
    assert code == 200 and 'iPhone &amp; &quot;电脑&quot;'.encode() in saved
    selected = b'0' if access == 'off' else b'1'
    assert re.search(rb'<select name=enabled>.*?</select>', saved).group().count(b'value=' + selected + b' selected') == 1
    print('PASS device management: defaults off, AP only, CSRF, form bounds, duplicate IPs, 12 addresses and NVS save')

    def submit(password, csrf=token, media=ctype):
        body = urlencode({'ssid': selected_ssid, 'password': password, 'token': csrf})
        return http(web, 'POST', '/configure', body, media, ap)

    bad_type, _, hint = submit('test+pass', media='text/plain')
    assert bad_type == 415 and hint
    assert submit('test+pass', csrf='00' * 16)[0] == 400
    assert http(web, 'POST', '/configure', 'a' * 769, ctype, ap)[0] == 413

    def wait_page(marker, limit=5):
        deadline = time.monotonic() + limit
        while time.monotonic() < deadline:
            status, _, current = http(web, 'GET', '/', host=ap)
            assert status == 200, status
            if marker in current:
                assert b'wrong-pass' not in current and b'test+pass' not in current
                return current
            time.sleep(0.2)
        raise AssertionError(f'setup page did not show {marker!r}')

    status, headers, _ = submit('wrong-pass')
    assert status == 303 and headers['Location'] == '/'
    wait_page(b'<p role=alert>')  # role=alert (rejected by the fake STA)
    status, _, setup = http(web, 'GET', '/network', host=ap)
    assert status == 200 and b'type=password' not in setup and b'test+pass' not in setup and print_mode in setup
    assert b'placeholder="QEMU &amp; Printer"' in setup and setup.endswith(b'</html>')
    assert http(web, 'GET', '/network', host='not-the-ap.example')[0] == 403
    name = '家用 & 7470D'
    settings = {'mode':'static', 'ip':actual_ip.decode(), 'mask':'255.255.255.0',
                'gateway':'192.168.4.254' if mac_acl else '192.168.4.2',
                'dns':'', 'hostname':'qemu-bridge', 'name':name, 'token':token}
    def submit_net(**changes):
        return http(web, 'POST', '/network', urlencode(settings | changes), ctype, ap)[0]
    assert submit_net(token='0'*32) == 400
    assert submit_net(gateway='192.168.1.1') == 400
    assert submit_net(hostname='qemu.local') == 400
    assert submit_net(ip=ap) == 400
    assert http(web, 'POST', '/resume', 'token=' + '0'*32, ctype, ap)[0] == 403
    if access == 'off':
        assert submit_net() == 303
    else:
        assert http(web, 'POST', '/resume', 'token=' + token, ctype, ap)[0] == 303
    wait_page(actual_ip if access == 'off' else ap.encode())
    wait_for('QEMU_SETUP saved and read from NVS', 5)
    wait_for('QEMU_SELFTEST ipp ready', 15)
    if access == 'off':
        wait_for('QEMU_SETUP static IPv4 and hostname applied', 1)
    status, _, page = http(lan_web, 'GET', '/', host=actual_ip.decode())
    assert status == 200 and b'name=token' not in page, status
    assert http(lan_web, 'GET', '/manage', host=actual_ip.decode())[0] == 404
    assert http(lan_web, 'GET', '/network', host=actual_ip.decode())[0] == 404
    assert http(lan_web, 'POST', '/rescan', urlencode({'token': token}), ctype, host=actual_ip.decode())[0] == 404
    assert http(lan_web, 'GET', '/access', host=actual_ip.decode())[0] == 404
    assert http(lan_web, 'POST', '/access', 'token=' + token, ctype, host=actual_ip.decode())[0] == 404
    assert http(lan_web, 'POST', '/resume', 'token=' + token, ctype, host=actual_ip.decode())[0] == 404
    state = json.loads(http(lan_web, 'GET', '/api/state', host=actual_ip.decode())[2])
    assert state['access'] == {'enabled': access != 'off', 'count': len(rule)}, state['access']
    assert state['usbip'] == {'state': 'disabled', 'listening': False, 'port': 3240, 'busid': '1-1',
                              'enabled': True, 'automatic': True, 'discovery': False, 'lastError': 'none', 'lastDenied': 'none',
                              'proxyBytes': 0, 'proxyUrbs': 0}, state['usbip']
    # Exercise the real management/NVS path with synthetic transport disabled.
    usbip_path = '/api/settings/usbip'
    status, _, raw = http(lan_web, 'GET', usbip_path, host='qemu-bridge.local')
    assert status == 200, status
    prefs = json.loads(raw)
    assert prefs['enabled'] and prefs['automatic'] and prefs['port'] == 3240
    assert http(lan_web, 'GET', usbip_path, host='bad.example')[0] == 403
    settings_type = 'application/x-espprint-settings'
    assert http(lan_web, 'POST', usbip_path, urlencode(dict(token='bad', enabled='0')), settings_type, 'qemu-bridge.local')[0] == 400
    for enabled in ('0', '1'):
        code, _, saved = http(lan_web, 'POST', usbip_path, urlencode(dict(token=prefs['token'], enabled=enabled)), settings_type, 'qemu-bridge.local')
        assert code == 200 and json.loads(saved)['enabled'] == (enabled == '1'), (code, saved)
    print('PASS USB/IP management: default on, CSRF/Host, persistent preference writes, synthetic transport remains disabled')
    stream = HTTPConnection('127.0.0.1', lan_web, timeout=5)
    try:
        stream.request('GET', '/events')
        response = stream.getresponse()
        assert response.status == 200 and response.getheader('Content-Type') == 'text/event-stream'
        assert [response.readline() for _ in range(3)] == [b'retry: 2000\n', b'\n', b'event: state\n']
        snapshot = response.readline()
        assert snapshot.startswith(b'data: ') and json.loads(snapshot[6:])['usbip'] == state['usbip']
        response.close()
    finally:
        stream.close()
    # Let the SSE request worker retire before allocating another connection
    # stack on PSRAM-less QEMU. The hub owns the detached stream.
    time.sleep(0.25)
    if access == 'off':
        assert state['printer']['name'] == name
        status, attrs = ipp(air, 0x000b)
        assert status == 0 and name.encode() in attrs
        print('PASS Wi-Fi setup: legacy DHCP, static addressing and DNS, no password reentry, NVS, new IP and IPP name')


def test_admin_setup(portal, web, air, debug, wait_for):
    ap, host = '192.168.4.1', 'qemu-bridge.local'
    form, media = 'application/x-www-form-urlencoded', 'application/x-espprint-settings'
    admin, net = '/api/settings/admin', '/api/settings/network'
    password, replacement = secrets.token_hex(18), secrets.token_hex(18)
    wait_for('QEMU_SETUP ready', 120)
    status, _, page = http(portal, 'GET', '/admin', host=ap)
    assert status == 200
    csrf = re.search(rb'name=token value=([a-f0-9]{32})', page).group(1).decode()
    def setup(current, authority=ap):
        return http(portal, 'POST', '/admin', urlencode(dict(token=csrf,current=current,replacement=password,confirm=password)), form, authority)
    assert setup('wrong-private-key')[0] == 403
    assert setup('qemu-private-fixture', 'bad.example')[0] == 403
    code, _, body = setup('qemu-private-fixture')
    assert code == 200 and password.encode() not in body, (code, body[:200])
    config = dict(token=csrf, mode='static', ip='192.168.4.50', mask='255.255.255.0', gateway='192.168.4.2',dns='',hostname='qemu-bridge',name='QEMU admin')
    assert http(portal, 'POST', '/network', urlencode(config), form, ap)[0] == 303
    wait_for('QEMU_SELFTEST ipp ready', 35)
    def req(method, path, body=None, cookie=None, authority=host, ctype=media):
        return http(web, method, path, body, ctype, authority, {'Cookie': cookie} if cookie else None)
    def status(cookie=None):
        code, _, body = req('GET', admin, cookie=cookie)
        assert code == 200 and password.encode() not in body
        return json.loads(body)
    def action(command, value='', cookie=None):
        return req('POST', admin, urlencode(dict(token=status(cookie)['csrf'],action=command,password=value)), cookie)
    assert status()['enabled'] and not status()['authenticated']
    assert req('GET', admin, authority='bad.example')[0] == 403
    assert req('GET', net)[0] == 401
    assert req('GET', '/api/settings/print')[0] == 401
    assert req('POST', '/api/settings/print', 'dpi=300')[0] == 401
    assert req('GET', '/api/settings/usbip')[0] == 401
    assert req('POST', '/api/settings/usbip', 'enabled=0')[0] == 401
    assert req('GET', '/api/settings/access')[0] == 401
    assert req('GET', '/api/settings/cloud')[0] == 401
    assert req('GET', '/api/usb-diagnostics')[0] == 401
    for path in ('/api/printer-target','/api/scan-target/test','/api/printer-fw/auto?enabled=1','/api/printer-fw?pid=1','/api/settings/printer-queues'):
        assert req('POST', path, '{}', ctype='application/json')[0] == 401, path
    assert json.loads(req('GET', '/api/settings/printer-queues')[2])['token'] == ''
    assert req('GET', '/api/printer-target')[0] == 200
    assert req('GET', '/update/status')[0] == 200
    assert ipp(air, 0x000b)[0] == 0
    # This cloud fixture is a Samsung print-only device; scan status is still public.
    assert req('GET', '/scan/status')[0] == 200
    assert req('GET', '/eSCL/ScannerCapabilities')[0] in (200, 503, 404)
    assert action('change', replacement)[0] == 401
    assert action('login','wrong-password-fixture')[0] == 401
    assert action('login',password)[0] == 429
    time.sleep(3.1)
    def login(value):
        code, headers, _ = action('login', value)
        assert code == 200, code
        raw = headers['Set-Cookie']
        assert 'HttpOnly' in raw and 'SameSite=Strict' in raw
        return raw.split(';',1)[0]
    cookie = login(password)
    assert status(cookie)['authenticated']
    assert req('GET', net, cookie=cookie)[0] == 200
    assert req('GET', net, cookie=cookie, authority='bad.example')[0] == 403
    assert req('POST','/api/printer-target','{}',cookie,ctype='text/plain')[0] == 415
    assert action('logout',cookie=cookie)[0] == 200
    assert req('GET',net,cookie=cookie)[0] == 401
    time.sleep(3.1)
    cookie = login(password)
    assert action('change',replacement,cookie)[0] == 200
    assert req('GET',net,cookie=cookie)[0] == 401
    time.sleep(3.1)
    cookie = login(replacement)
    usbip = '/api/settings/usbip'
    prefs = json.loads(req('GET', usbip, cookie=cookie)[2])
    assert prefs['enabled'] and prefs['automatic'] and prefs['port'] == 3240
    assert req('POST', usbip, urlencode(dict(token=prefs['token'], enabled='0')), cookie)[0] == 200
    assert not json.loads(req('GET', usbip, cookie=cookie)[2])['enabled']
    assert http(debug, 'POST','/reboot')[0] == 200
    wait_for('QEMU_SELFTEST ipp ready', 90, occurrences=2)
    assert status()['enabled'] and not status(cookie)['authenticated']
    cookie = login(replacement)
    assert status(cookie)['authenticated']
    prefs = json.loads(req('GET', usbip, cookie=cookie)[2])
    assert not prefs['enabled'] and prefs['automatic'], prefs
    assert req('POST', usbip, urlencode(dict(token=prefs['token'], enabled='1')), cookie)[0] == 200
    assert json.loads(req('GET', usbip, cookie=cookie)[2])['enabled']
    print('PASS USB/IP settings: default enabled, administrator protection, explicit disable persists through reboot and re-enable')
    print('PASS LAN admin: explicit private setup, credential persistence, login throttling, logout, password change, reboot, management route protection and public print/scan discovery')


def test_lan_settings(web, air, wait_for):
    host = 'qemu-bridge.local'
    net = '/api/settings/network'
    acl = '/api/settings/access'
    ctype = 'application/x-espprint-settings'

    def get(path, authority=host):
        code, headers, data = http(web, 'GET', path, host=authority)
        assert code == 200 and headers.get('Cache-Control') == 'no-store', (code, data)
        assert b'password' not in data and b'test+pass' not in data
        return json.loads(data)

    def post(path, settings, media=ctype):
        return http(web, 'POST', path, urlencode(settings), media, host)[0]

    before = get(net)
    assert before['mode'] == 'static' and before['ip'] == '192.168.4.50', before
    assert get(net, '192.168.4.50:80') == before
    assert http(web, 'GET', net, host='not-the-bridge.example')[0] == 403
    fields = {k:v for k,v in before.items() if k != 'defaultHostname'}
    assert post(net, fields, 'application/x-www-form-urlencoded') == 400
    assert post(net, fields | {'token':'0' * 32}) == 400
    assert post(net, fields | {'gateway':'192.168.1.1'}) == 400
    assert post(net, fields) == 200
    assert get(net) == before

    previous = get(acl)
    assert not previous['enabled'] and len(previous['devices']) == 1
    assert previous['currentMac'] == '', 'QEMU forwarded across the gateway; MAC must not resolve'
    assert http(web, 'GET', acl, host='not-the-bridge.example')[0] == 403
    rules = {'token':previous['token'], 'enabled':'1'}
    for i in range(12):
        rules.update({f'ip{i}':'', f'name{i}':'', f'print{i}':'0', f'scan{i}':'0'})
    rules.update(ip0='192.168.4.77', name0='"Guest"', print0='1')
    assert post(acl, rules | {'ip1':rules['ip0'], 'name1':'Duplicate', 'scan1':'1'}) == 400
    assert post(acl, rules) == 200
    assert get(acl)['devices'] == [{'ip':'192.168.4.77', 'name':'"Guest"', 'print':True, 'scan':False}]
    state = json.loads(http(web, 'GET', '/api/state')[2])
    assert state['access'] == {'enabled':True, 'count':1}
    assert http(air, 'POST', '/ipp/print', ipp_request(0x000b), 'application/ipp')[0] == 403
    assert http(web, 'GET', '/eSCL/ScannerCapabilities')[0] == 403
    assert post(acl, rules | {'enabled':'0'}) == 200
    assert ipp(air, 0x000b)[0] == 0
    assert http(web, 'GET', '/eSCL/ScannerCapabilities')[0] == 200

    assert post(net, fields | {'mode':'dhcp', 'name':'Office "Bridge"'}) == 202
    wait_for('QEMU_SETTINGS restart requested', 4)
    applied = get(net)
    assert applied['mode'] == 'dhcp' and applied['ip'] == '' and applied['name'] == 'Office "Bridge"'
    print('PASS LAN settings: host and CSRF checks, no secrets, network persistence, live ACL without reboot')


def test_cloud_consent(web, log_text, exercise=None, debug=None):
    authority = 'qemu-bridge.local'
    path = '/api/settings/cloud'
    media = 'application/x-espprint-settings'
    def get():
        code, _, data = http(web, 'GET', path, host=authority)
        assert code == 200, (code, data)
        return json.loads(data)
    def csrf():
        code, _, body = http(web, 'GET', '/api/settings/network', host=authority)
        assert code == 200, code
        return json.loads(body)['token']

    actual = get()
    assert {k: actual[k] for k in ('enabled','flags','online')} == {'enabled': True, 'flags': 0, 'online': False}
    assert http(web, 'GET', path, host='unrelated.example')[0] == 403
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils

    def request(*, body_csrf=None, host=authority):
        return http(web, 'POST', path, f'{csrf() if body_csrf is None else body_csrf}\nchallenge', media, host)

    def proof(nonce, flags, scalar=1, domain=b'OPCLD001'):
        signed = domain + bytes.fromhex(nonce) + bytes([flags])
        key = ec.derive_private_key(scalar, ec.SECP256R1())  # QEMU test key only.
        r, s = utils.decode_dss_signature(key.sign(signed, ec.ECDSA(hashes.SHA256())))
        return 'grant:' + (r.to_bytes(32, 'big') + s.to_bytes(32, 'big')).hex()

    def post(command):
        return http(web, 'POST', path, f'{csrf()}\n{command}', media, authority)

    def submit(flags, proof, rotate=False):
        command = 'rotate\n' if rotate else ''
        return post(f'{command}{flags}\n{proof}')

    def retry_submit(flags, proof, rotate=False):
        for _ in range(60):
            answer = submit(flags, proof, rotate)
            if answer[0] != 503:
                return answer
            time.sleep(0.2)
        raise AssertionError('cloud settings remained busy')

    assert retry_submit(7, '00000000')[0] == 403

    def challenge():
        status, _, data = request()
        assert status == 200, (status, data)
        parsed = json.loads(data)
        assert re.fullmatch('[0-9a-f]{64}', parsed['challenge']) and 1 <= parsed['expiresIn'] <= 600
        return parsed['challenge']

    def authorize_web(flags):
        assert request(body_csrf='wrong')[0] == 403
        assert request(host='unrelated.example')[0] == 403
        nonce = challenge()
        assert challenge() == nonce  # A reload or second browser does not cancel an active request.
        signature = proof(nonce, flags)
        assert retry_submit(flags ^ 4, signature)[0] == 403, 'grant must bind exact permissions'
        assert retry_submit(flags, proof('00'*32, flags))[0] == 403, 'grant must bind device challenge'
        assert retry_submit(flags, proof(nonce, flags, scalar=2))[0] == 403, 'unknown signer'
        assert retry_submit(flags, proof(nonce, flags, domain=b'ESPSIGN1'))[0] == 403, 'wrong signature domain'
        assert retry_submit(flags, signature[:-1])[0] == 403, 'malformed signature'
        status, _, data = retry_submit(flags, signature)
        assert status == 200, (status, data)
        reply = json.loads(data)
        assert reply['flags'] == flags and re.fullmatch('[0-9a-f]{64}', reply['enrollment'])
        assert get()['flags'] == flags
        assert retry_submit(flags, signature)[0] == 403, 'one-use grant replay'
        assert challenge() != nonce
        assert retry_submit(flags, signature)[0] == 403, 'old grant under new challenge'
        print('PASS signed workbench cloud authorization without UART: CSRF, host, signer, device nonce, exact scope, replay')
        return reply['enrollment']

    def authorize(flags):
        start = len(log_text())
        assert http(web, 'POST', '/test/ota-arm')[0] == 204
        for _ in range(30):
            if match := re.search(r'OTA one-time code: (\d{8})', log_text()[start:]):
                break
            time.sleep(0.1)
        else:
            raise AssertionError('missing fixture authorization code')
        time.sleep(0.2)
        payload = f'{csrf()}\n{flags}\n{match[1]}'
        status, _, data = http(web, 'POST', path, payload, media, authority)
        assert status == 200, (status, data)
        reply = json.loads(data)
        assert reply['flags'] == flags and re.fullmatch('[0-9a-f]{64}', reply['enrollment'])
        assert get()['flags'] == flags
        assert retry_submit(flags, match[1])[0] == 403
        return reply['enrollment']

    enrollment = authorize_web(1 if exercise else 7)
    assert post('ota-on')[0] == 403  # Manual grants retain their signed scope.
    if exercise:
        exercise(enrollment, authorize_web, get)
    else:
        assert authorize(7) == enrollment  # Existing physical fallback does not rotate the device identity.
    nonce = challenge()
    assert post('off')[0] == 200
    disabled = {'enabled': False, 'flags': 0, 'online': False, 'autoRegistration': True,
                'autoManaged': False, 'registration': 'off', 'deviceRef': '',
                'cloudLink': 'off', 'lastCloudSuccessAgo': -1,
                'remotePrint': False, 'remoteState': 'off'}
    assert get() == disabled
    assert request()[0] == 403
    assert submit(3, proof(nonce, 3))[0] == 403
    if debug:
        start = len(log_text())
        assert http(debug, 'POST', '/reboot')[0] == 200
        deadline = time.monotonic() + 45
        while 'QEMU_SELFTEST ipp ready' not in log_text()[start:]:
            assert time.monotonic() < deadline, 'QEMU did not restart'
            time.sleep(0.2)
        assert get() == disabled, 'explicit off must survive restart'
    assert post('on')[0] == 200
    actual = get()
    assert {k: actual[k] for k in ('enabled','flags','online')} == {'enabled': True, 'flags': 0, 'online': False}
    assert retry_submit(3, proof(nonce, 3))[0] == 403, 'turning off invalidates pending grants'
    nonce = challenge()
    assert retry_submit(3, proof(nonce, 3), rotate=True)[0] == 403, 'normal consent cannot re-key'
    rekey = proof(nonce, 11)
    assert retry_submit(3, rekey)[0] == 403, 'rotation grants cannot be used for normal consent'
    status, _, data = retry_submit(3, rekey, rotate=True)
    assert status == 200, (status, data)
    changed = json.loads(data)['enrollment']
    assert re.fullmatch('[0-9a-f]{64}', changed) and changed != enrollment
    assert retry_submit(3, rekey, rotate=True)[0] == 403
    assert authorize_web(3) == changed, 'new code remains stable until another rotation'
    assert post('off')[0] == 200
    print('PASS local cloud preference: default ready, disable/re-enable, scoped rotation and old grant rejection')


CLOUD_PORT = 18767  # Fixed by the dedicated QEMU image; never a configurable remote host.


@contextmanager
def local_cloud(folder, cups_fixture=None):
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
    node = shutil.which('node')
    if not node:
        raise RuntimeError('--cloud requires Node.js with node:sqlite')
    key = ec.derive_private_key(1, ec.SECP256R1())  # QEMU fixture only
    public = key.public_key().public_bytes(Encoding.DER, PublicFormat.SubjectPublicKeyInfo).hex()
    admin = secrets.token_hex(32)
    env = dict(os.environ, QEMU_CONTROL_DIR=str(folder), QEMU_CONTROL_PUBLIC=public,
               HP_FIRMWARE_DIRS=str((folder / 'hp').resolve()),
               QEMU_CONTROL_ADMIN_HASH=hashlib.sha256(admin.encode()).hexdigest())
    if cups_fixture:
        env['QEMU_CUPS_FIXTURE'] = str(cups_fixture.resolve())
    script = rf"""
import {{ driverSpecs }} from './server/oneprint-control/driver-check.js';
import {{ control }} from './server/oneprint-control/server.js';
import {{ createServer as releaseServer }} from './server/oneprint-api/server.js';
import {{ checkOtaForProfile }} from './server/oneprint-api/publish.js';
import {{ createServer }} from 'node:http';
import {{ existsSync, readFileSync }} from 'node:fs';
import {{ createPublicKey }} from 'node:crypto';
import {{ join }} from 'node:path';
const dir=process.env.QEMU_CONTROL_DIR;
const key=createPublicKey({{key:Buffer.from(process.env.QEMU_CONTROL_PUBLIC,'hex'),format:'der',type:'spki'}});
const cups=process.env.QEMU_CUPS_FIXTURE;
const cupsOptions=cups?{{
  references:()=>({{'canon-g3010-ivec':{{signature:driverSpecs['canon-g3010-ivec'].signature,ppdSha256:'a'.repeat(64),outputSha256:'b'.repeat(64)}}}}),
  convert:async()=>{{
    if(existsSync(join(dir,'cups-delay')))await new Promise(r=>setTimeout(r,1100));
    return readFileSync(cups);
  }},
}}:{{}};
const cloud=control({{...cupsOptions,allowLegacyAdmin:true,dbPath:join(dir,'control.sqlite'),dataDir:dir,adminHash:process.env.QEMU_CONTROL_ADMIN_HASH,
  profileKey:()=>key,otaKey:()=>key,validateOta:(bytes,k)=>checkOtaForProfile(bytes,k,'ESPPRINT/QEMU/1\0')}});
const release=releaseServer({{dataDir:dir,privateDir:null}});
const artifact=/^\/ota\/v1\/esp32s3-n16r8\/([a-f0-9]{{64}})\.espota$/;
createServer((req,res)=>{{
  const sha=artifact.exec(req.url)?.[1];
  if(req.method==='GET' && sha && existsSync(join(dir,'interrupt-download'))) {{
    const bytes=readFileSync(join(dir,'ota','esp32s3-n16r8',`${{sha}}.espota`));
    res.writeHead(200,{{'Content-Length':bytes.length,'Connection':'close','Content-Type':'application/octet-stream'}});
    return res.end(bytes.subarray(0,8192));
  }}
  if(req.method==='GET' && sha && existsSync(join(dir,'slow-download'))) {{
    const bytes=readFileSync(join(dir,'ota','esp32s3-n16r8',`${{sha}}.espota`));
    res.writeHead(200,{{'Content-Length':bytes.length,'Connection':'close','Content-Type':'application/octet-stream'}});
    let sent=0;
    const started=Date.now();
    const timer=setInterval(()=>{{
      if(Date.now()-started>=95000){{clearInterval(timer);res.end(bytes.subarray(sent));}}
      else {{res.write(bytes.subarray(sent,sent+1024));sent+=1024;}}
    }},1000);
    res.on('close',()=>clearInterval(timer));
    return;
  }}
  if(req.method==='POST' && req.url==='/api/v1/control/register' && existsSync(join(dir,'registration-offline'))) {{
    res.writeHead(503,{{'Content-Type':'application/json','Content-Length':2}});
    return res.end('{{}}');
  }}
  if(req.method==='POST' && req.url==='/api/v1/control/register' && existsSync(join(dir,'registration-pending'))) {{
    res.writeHead(202,{{'Content-Type':'application/json','Content-Length':2}});
    return res.end('{{}}');
  }}
  if(cups && req.method==='POST' && req.url==='/api/v1/control/cups' && existsSync(join(dir,'cups-corrupt'))) {{
    const write=res.writeHead.bind(res);
    res.writeHead=(code,headers)=>write(code,code===200?{{...headers,'X-Output-SHA256':'0'.repeat(64)}}:headers);
  }}
  const hp=/^\/firmware\/v1\/([a-f0-9]{{64}})\.dl$/.exec(req.url);
  if(req.method==='GET' && hp) {{
    const p=join(dir,'hp',hp[1]+'.dl');
    if(existsSync(p)) {{
      const b=readFileSync(p);
      res.writeHead(200,{{'Content-Length':b.length,'Connection':'close','Content-Type':'application/octet-stream'}});
      return res.end(b);
    }}
    res.writeHead(404,{{'Content-Length':0}});
    return res.end();
  }}
  (sha ? release : cloud).emit('request',req,res);
}}).listen({CLOUD_PORT},'127.0.0.1',()=>console.log('ready'));
"""
    private = Path(os.environ.get('ONEPRINT_PRIVATE_ROOT', ROOT.parent / 'OnePrint-Private')).resolve()
    if not (private / 'server/oneprint-control/server.js').is_file():
        raise RuntimeError('--cloud needs ONEPRINT_PRIVATE_ROOT pointing at the separate private checkout')
    with (folder / 'control.log').open('w+b') as log:
        server = subprocess.Popen([node, '--input-type=module', '-e', script], cwd=private, env=env,
                                  stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                                  creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        try:
            for _ in range(80):
                if server.poll() is not None:
                    break
                if b'ready' in (folder / 'control.log').read_bytes():
                    yield admin, key
                    return
                time.sleep(0.1)
            raise RuntimeError('Local cloud fixture did not start: ' +
                               (folder / 'control.log').read_text('utf-8', errors='replace'))
        finally:
            if server.poll() is None:
                server.terminate()
            server.wait(timeout=10)


def test_cloud_driver(web, air, log_text, folder, fixture):
    # Signed automatic registration, a multi-record response and simulated USB.
    out = fixture.read_bytes()
    if len(out)<=32768:
        # Force multiple records even when the compressed A4 test page fits
        # one. This transport-only fixture is never sent to physical USB.
        fixture=folder/'multiblock.prn'
        out=out[:2048]+bytes(range(256))*256+out[2048:]
        fixture.write_bytes(out)
    marker = f'QEMU_RAW bytes={len(out)} crc32={zlib.crc32(out):08x} abort=0'
    path, host = '/api/cups-print', 'qemu-bridge.local'
    with local_cloud(folder, fixture) as (token, _):
        def submit(ticket):
            return http(web, 'POST', path, b'%PDF-1.7\n'+bytes(range(256))*40,
                        'application/x-oneprint-cups-pdf', host,
                        extra_headers={'X-OnePrint-Cups-Ticket':ticket} if ticket else None)

        def offer(reason):
            deadline=time.monotonic()+50
            while time.monotonic()<deadline:
                code,_,data=http(web,'GET',path,host=host)
                if code==200 and json.loads(data).get('reason')==reason:
                    return json.loads(data)['ticket']
                time.sleep(.3)
            raise AssertionError(('missing offer',reason,data))

        assert http(web,'POST','/test/cups-canon')[0]==204
        ticket=offer('unmatched')
        def arm(on, key):
            code,_,body=http(web,'POST',path,b'', 'application/x-oneprint-system-'+('on' if on else 'off'),host,
                extra_headers={'X-OnePrint-Cups-Ticket':key})
            return code,json.loads(body)
        assert arm(True,'0'*32)[0]==409
        code,grant=arm(True,ticket)
        assert code==200 and grant['systemAvailable'] and grant['systemRemaining']>290,(code,grant)
        assert arm(False,ticket)[1]['systemRemaining']==0
        assert ipp(air,2,urf_page(8))[0]>=0x400
        assert arm(True,ticket)[0]==200
        code,reply=ipp(air,2,urf_page(8))
        assert code==0 and log_text().count(marker)==1,(code,reply[:300],log_text()[-1200:])
        assert arm(True,ticket)[0]==409
        assert ipp(air,2,urf_page(8))[0]>=0x400
        ticket=offer('unmatched')
        assert arm(True,ticket)[0]==200
        code,reply=ipp(air,5)
        key=b'job-id\x00\x04'
        assert code==0 and key in reply
        job=struct.unpack_from('!I',reply,reply.index(key)+len(key))[0]
        ph=bytearray(1796)
        for offset,value in [(276,300),(280,300),(372,2480),(376,3508),(384,8),(388,8),(392,2480),(400,18),(420,1)]:
            struct.pack_into('!I',ph,offset,value)
        pwg=b'RaS2'+ph+urf_page(8)[44:]
        packet=ipp_request(6,pwg,job_id=job,doc_format='image/pwg-raster')
        # Python streams an iterable as HTTP chunks, without Content-Length.
        status,_,reply=http(air,'POST','/ipp/print',[packet[:90],packet[90:175],packet[175:]],'application/ipp')
        assert status==200 and len(reply)>8
        code=struct.unpack_from('!H',reply,2)[0]
        assert code==0 and log_text().count(marker)==2,(code,reply[:250],log_text()[-850:])
        ticket=offer('unmatched')
        status,_,body=submit(ticket)
        assert status==200 and json.loads(body)['sent'], (status,body)
        assert log_text().count(marker)==3
        assert http(web,'POST','/test/cups-mismatch')[0]==204
        new=offer('mismatch')
        assert new!=ticket and submit(ticket)[0]==409 and submit(None)[0]==409
        status,_,body=submit(new)
        assert status==200 and json.loads(body)['sent'],(status,body)
        assert log_text().count(marker)==4 and submit(new)[0]==409
        assert json.loads(http(web,'GET','/api/usb-printer',host=host)[2])['driver']=='generic-pcl5e'
        result=http(CLOUD_PORT,'GET','/api/v1/control/admin/cups',extra_headers={'Authorization':'Bearer '+token})
        assert [j['state'] for j in json.loads(result[2])['jobs']]==['usb_sent']*4
        print('PASS system print grant, revoke, replay, signed URF/PWG Create-Job & Send-Document, signed CUPS blocks, unmatched and mismatch, one-use tickets, USB CRC and receipts')


def test_cloud_auto(web, debug, log_text, folder, cups_fixture=None):
    path = '/api/settings/cloud'
    # Emulate an older server's pending response before switching to the
    # current automatic registration implementation.
    pending_fixture = folder/'registration-pending'
    pending_fixture.touch()
    with local_cloud(folder, cups_fixture) as (token, key):
        def api(route, payload=None):
            status, _, body = http(CLOUD_PORT, 'GET' if payload is None else 'POST', '/api/v1/control/admin/' + route,
                                   None if payload is None else json.dumps(payload), 'application/json',
                                   extra_headers={'Authorization': 'Bearer ' + token})
            return status, json.loads(body)

        def local(route=path):
            status, _, body = http(web, 'GET', route, host='qemu-bridge.local')
            assert status == 200, status
            return json.loads(body)

        def post(command):
            csrf = local('/api/settings/network')['token']
            return http(web, 'POST', path, csrf+'\n'+command, 'application/x-espprint-settings', 'qemu-bridge.local')[0]

        def wait(fn, predicate):
            deadline = time.monotonic()+35
            while time.monotonic()<deadline:
                value=fn()
                if predicate(value):
                    return value
                time.sleep(.25)
            raise AssertionError('Automatic cloud state did not converge: '+str(value))

        def view():
            status, data=api('devices')
            assert status==200
            return data

        def reboot():
            start=len(log_text())
            assert http(debug, 'POST', '/reboot')[0]==200
            wait(lambda:log_text()[start:], lambda s:'QEMU_SELFTEST ipp ready' in s)

        state=wait(local,lambda s:s['registration']=='pending')
        pending=view()
        assert not pending['devices'] and not pending['tasks']
        ref=state['deviceRef']
        assert re.fullmatch(r'op-[0-9a-f]{24}',ref)
        assert state['deviceRef']==ref and state['flags']==0 and not state['online']
        assert state['cloudLink']=='ok' and state['lastCloudSuccessAgo']>=0
        assert post('permissions\n7')==403
        outage=folder/'registration-offline'
        outage.touch()
        try:
            failed=wait(local,lambda s:s['cloudLink']=='unreachable')
            assert failed['registration']=='pending' and failed['lastCloudSuccessAgo']>=0
            assert failed['deviceRef']==ref and not failed['online']
        finally:
            outage.unlink()
        wait(local,lambda s:s['cloudLink']=='ok')
        reboot()
        state=wait(local,lambda s:s['registration']=='pending')
        assert state['deviceRef']==ref and not view()['devices']
        pending_fixture.unlink()
        approved=wait(local,lambda s:s['online'])
        assert approved['autoManaged'] and approved['flags']==7 and approved['deviceRef']==ref
        assert approved['cloudLink']=='ok' and approved['lastCloudSuccessAgo']>=0
        data=wait(view,lambda d:d['devices'] and d['devices'][0]['online'])
        assert len(data['devices'])==1 and data['devices'][0]['id']==ref
        assert data['devices'][0]['deviceMac']=='020000000001' and data['devices'][0]['signedDevice']==1
        assert not data['pending'] and data['devices'][0]['report']['allowOta'] and data['devices'][0]['report']['allowProfile']
        assert post('ota-off')==409
        assert local()['flags']==7
        assert post('ota-on')==200
        assert local()['flags']==7
        assert post('permissions\n1')==200
        data=wait(view,lambda d:not d['devices'][0]['report']['allowProfile'])
        assert local()['flags']==3 and data['devices'][0]['report']['allowOta']
        assert not data['devices'][0]['report']['allowProfile']
        assert post('permissions\n7')==200
        wait(view,lambda d:d['devices'][0]['report']['allowOta'] and d['devices'][0]['report']['allowProfile'])
        # A signed catalog published from the admin page is downloaded, adopted
        # and confirmed in a later report; a diagnostics request then completes.
        import struct
        from cryptography.hazmat.primitives import hashes
        from cryptography.hazmat.primitives.asymmetric import ec, utils
        entries = [(0x04a9, 0x176d, b'canon-mg2500', b'', b'MG2500 series', b'')]
        body = bytearray(b'OPC1' + struct.pack('<III', 2, len(entries), 0))
        for vid, pid, driver, mfg, mdl, cmd in entries:
            body += struct.pack('<HHBBBB', vid, pid, len(driver), len(mfg), len(mdl), len(cmd))
            body += driver + mfg + mdl + cmd
        struct.pack_into('<I', body, 12, len(body))
        r, s = utils.decode_dss_signature(key.sign(bytes(body), ec.ECDSA(hashes.SHA256())))
        wire = (bytes(body) + r.to_bytes(32, 'big') + s.to_bytes(32, 'big')).hex()
        assert api('action', {'action': 'publish_catalog', 'id': 'catalog', 'wire': wire})[0] == 200
        wait(view, lambda d: d['devices'][0]['report'].get('catalog') == 2)
        assert api('action', {'action': 'diagnostics', 'id': ref})[0] == 200
        wait(view, lambda d: any(t['kind'] == 'diag' and t['state'] == 'completed' for t in d['tasks']))
        print('PASS cloud catalog download/adoption and diagnostics upload')
        # An HP firmware download task is fetched by the device, verified
        # against its SHA-256 and reported as downloaded.
        import hashlib
        dl = bytes(range(256)) * 512
        dl_sha = hashlib.sha256(dl).hexdigest()
        (folder / 'hp').mkdir(exist_ok=True)
        (folder / 'hp' / (dl_sha + '.dl')).write_bytes(dl)
        assert api('action', {'action': 'dl', 'id': ref, 'sha256': dl_sha})[0] == 200
        wait(view, lambda d: any(t['kind'] == 'dl' and t['state'] == 'downloaded' for t in d['tasks']))
        print('PASS cloud HP .dl download task: verified and reported')
        if cups_fixture:
            assert http(web,'POST','/test/cups-canon')[0]==204
            wait(lambda:local('/api/cups-print'),lambda s:s['ready'])
            sample=b'%PDF-1.4\n'+bytes(range(256))*40+b'\n%%EOF\n'
            code,_,answer=http(web,'POST','/api/cups-print',sample,'application/x-oneprint-cups-pdf','qemu-bridge.local')
            assert code==200 and json.loads(answer)=={'sent':True},(code,answer)
            out=cups_fixture.read_bytes()
            assert f'QEMU_RAW bytes={len(out)} crc32={zlib.crc32(out):08x} abort=0' in log_text()
            wait(lambda:api('cups')[1],lambda d:any(j['device']==ref and j['state']=='usb_sent' for j in d['jobs']))
            print('PASS signed streaming CUPS transport, synthetic USB CRC and signed receipt')
            assert not local()['remotePrint']
            assert post('print-on')==200 and local()['remotePrint']
            wait(view,lambda d:d['devices'][0]['report'].get('remotePrint')=='cups')
            assert not view()['devices'][0]['remote']
            job=next(j['id'] for j in api('cups')[1]['jobs'] if j['state']=='usb_sent')
            assert api('action',{'action':'confirm_cups_print','id':ref,'job':job,'verdict':'passed'})[0]==200
            device=view()['devices'][0]
            assert device['grade']=='cups_verified' and device['remote']['format']=='cups'
            import uuid
            key=str(uuid.uuid4())
            start=len(log_text())
            code,_,result=http(CLOUD_PORT,'POST','/api/v1/control/admin/remote',sample,'application/pdf',
                extra_headers={'Authorization':'Bearer '+token,'X-Print-Device':ref,'X-Print-Job':key,
                               'X-Print-Target':device['remote']['target']})
            assert code==201,(code,result)
            data=wait(view,lambda d:d['remoteJobs'][0]['state'] not in ('queued','offered','printing'))
            assert data['remoteJobs'][0]['state']=='sent',data['remoteJobs'][0]
            assert log_text()[start:].count(f'QEMU_RAW bytes={len(out)} crc32={zlib.crc32(out):08x} abort=0')==1
            assert api('remote-review',{'id':key,'action':'paper_verified'})[0]==200
            assert post('print-off')==200 and not local()['remotePrint']
            print('PASS remote print: opt-in, CUPS approval, signed fetch/start, exactly one USB CRC and receipt')
        reboot()
        assert wait(local,lambda s:s['online'])['flags']==7
        assert post('off')==200
        reboot()
        assert not local()['enabled'] and local()['registration']=='off'
        assert local()['cloudLink']=='off' and local()['lastCloudSuccessAgo']==-1
        assert api('action',{'action':'revoke','id':ref})[0]==200
        assert post('on')==200
        revoked=wait(local,lambda s:s['registration']=='revoked')
        assert revoked['deviceRef']==ref and revoked['flags']==0 and not revoked['online']
        assert revoked['cloudLink']=='ok' and revoked['lastCloudSuccessAgo']>=0
        assert not view()['pending'] and view()['devices'][0]['report'] is None
        print('PASS auto registration: zero local steps, legacy pending, automatic enrollment, separate scopes, persistence and revocation')


def test_cloud_protocol(web, debug, log_text, folder, image, rollback=False):
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    with local_cloud(folder) as (token, key):
        def api(path, data=None, authenticated=True):
            return http(CLOUD_PORT, 'GET' if data is None else 'POST', '/api/v1/control/admin/' + path,
                        None if data is None else json.dumps(data), 'application/json',
                        extra_headers={'Authorization': 'Bearer ' + token} if authenticated else None)

        def view():
            code, _, data = api('devices')
            assert code == 200, code
            return json.loads(data)

        def wait_for_view(predicate, timeout=30):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                value = view()
                if predicate(value):
                    return value
                time.sleep(0.25)
            raise AssertionError(f'Unexpected cloud fixture state: {value}')

        def exercise(enrollment, authorize, local):
            assert api('devices', authenticated=False)[0] == 401
            assert view()['devices'] == [] and not local()['online']
            device = 'qemu-samsung'
            assert api('action', {'action': 'enroll', 'id': device, 'enrollment': enrollment})[0] == 200
            identity = hashlib.sha256(b'04e8:3297\nSamsung\nML-191x Test Fixture\nSPL').digest()

            def wire(revision, selector, signer=key, target=identity):
                data = struct.pack('<4sII32s', b'OPP1', revision, selector, target)
                r, s = utils.decode_dss_signature(signer.sign(data, ec.ECDSA(hashes.SHA256())))
                return (data + r.to_bytes(32, 'big') + s.to_bytes(32, 'big')).hex()

            def action(payload):
                return api('action', {'id': device, **payload})[0]

            def report(data):
                return data['devices'][0]['report'] or {}

            def profile(payload):
                return action({'action': 'profile', 'wire': payload})

            snapshot = wait_for_view(report)
            status = report(snapshot)
            assert status['printer'] == dict(vid=0x04e8, pid=0x3297, mfg='Samsung',
                                             mdl='ML-191x Test Fixture', cmd='SPL',
                                             driver='generic-spl2', identity=identity.hex()), status
            assert status['diagnostics']['events'] and 'fixture-private-serial' not in json.dumps(snapshot)
            assert not status['allowOta'] and not status['allowProfile'] and profile(wire(1, 1)) == 400
            assert authorize(5) == enrollment
            wait_for_view(lambda v: report(v).get('allowProfile'))
            assert profile(wire(1, 1, ec.derive_private_key(2, ec.SECP256R1()))) == 400
            assert profile(wire(1, 1, target=bytes(32))) == 400

            def run_profile(payload, state, driver):
                old_ids = {t['id'] for t in view()['tasks']}
                assert profile(payload) == 200
                current = wait_for_view(lambda v: any(t['id'] not in old_ids and t['state'] == state
                                                       for t in v['tasks']))
                assert report(current)['printer']['driver'] == driver
                assert report(current)['result']['state'] == state
                queues = json.loads(http(web, 'GET', '/api/settings/printer-queues', host='qemu-bridge.local')[2])
                assert queues['queues'][0]['driver'] == driver, queues

            run_profile(wire(2, 1), 'applied', 'samsung-ml191x-252x')
            run_profile(wire(1, 0), 'failed', 'samsung-ml191x-252x')
            run_profile(wire(3, 0), 'applied', 'generic-spl2')
            test_cloud_ota(web, debug, log_text, folder, image, action, report, wait_for_view,
                           authorize, enrollment, rollback)
            assert action({'action': 'revoke'}) == 200
            snapshot = view()['devices'][0]
            assert snapshot['report'] is None and not snapshot['online']
            deadline = time.monotonic() + 12
            while local()['online'] and time.monotonic() < deadline:
                time.sleep(0.25)
            assert not local()['online'] and view()['devices'][0]['report'] is None
            print('PASS cloud protocol: real control server, private snapshot, consent, signed apply/restore, downgrade and revocation')

        test_cloud_consent(web, log_text, exercise, debug=debug)


def test_cloud_cups(web, log_text, folder, fixture):
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    from concurrent.futures import ThreadPoolExecutor
    host = 'qemu-bridge.local'
    path = '/api/cups-print'
    payload = b'%PDF-1.4\n%% Synthetic transport test only\n%%EOF\n'
    out = fixture.read_bytes()
    marker = f'QEMU_RAW bytes={len(out)} crc32={zlib.crc32(out):08x} abort=0'
    with local_cloud(folder, fixture) as (token, key):
        def api(endpoint, data=None):
            return http(CLOUD_PORT, 'GET' if data is None else 'POST', '/api/v1/control/admin/' + endpoint,
                        None if data is None else json.dumps(data), 'application/json',
                        extra_headers={'Authorization': 'Bearer ' + token})

        def action(data):
            return api('action', {'id': 'qemu-cups', **data})[0]

        def ready(value):
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                code, _, data = http(web, 'GET', path, host=host)
                if code == 200 and json.loads(data)['ready'] is value:
                    return json.loads(data)
                time.sleep(0.2)
            raise AssertionError((code, data, value))

        def submit(ticket=None):
            return http(web, 'POST', path, payload, 'application/x-oneprint-cups-pdf', host,
                        extra_headers={'X-OnePrint-CUPS-Ticket': ticket} if ticket else None)

        def records():
            code, _, data = api('cups')
            assert code == 200, data
            return json.loads(data)

        def exercise(enrollment, authorize, local):
            assert action({'action': 'enroll', 'enrollment': enrollment}) == 200
            ready(False)
            assert http(web, 'GET', path, host='not-oneprint.invalid')[0] == 403
            assert submit()[0] == 409
            assert http(web, 'POST', '/test/cups-canon')[0] == 204
            ready(True)
            assert http(web, 'POST', path, payload, 'application/pdf', host)[0] == 400
            # Existing print/scan permissions also govern the conversion path.
            acl_path = '/api/settings/access'
            acl = json.loads(http(web, 'GET', acl_path, host=host)[2])
            acl_fields = {'token': acl['token'], 'enabled': '1'}
            for i in range(12):
                acl_fields.update({f'ip{i}':'', f'name{i}':'', f'print{i}':'0', f'scan{i}':'0'})
            acl_fields.update(ip0='192.168.4.77', name0='Not this client', scan0='1')
            assert http(web, 'POST', acl_path, urlencode(acl_fields), 'application/x-espprint-settings', host)[0] == 200
            assert submit()[0] == 403
            assert http(web, 'POST', acl_path, urlencode(acl_fields | {'enabled':'0'}), 'application/x-espprint-settings', host)[0] == 200
            # Check that a complete but corrupted response is never sent to USB.
            bad = folder / 'cups-corrupt'
            bad.touch()
            status, _, body = submit()
            assert status == 502 and json.loads(body) == {'error':'conversion_failed'}, (status, body)
            assert any(j['state'] == 'usb_unconfirmed' for j in records()['jobs']), records()
            bad.unlink()
            assert marker not in log_text()
            # Replacing the attached printer while the job is converting is
            # prohibited, even if a same-model printer comes back subsequently.
            delay = folder / 'cups-delay'
            delay.touch()
            with ThreadPoolExecutor(max_workers=1) as executor:
                job = executor.submit(submit)
                for _ in range(80):
                    if job.done():
                        raise AssertionError(('conversion exited early', job.result(), records()))
                    if any(j['state'] == 'converting' for j in records()['jobs']):
                        break
                    time.sleep(0.03)
                else:
                    raise AssertionError('conversion was not started')
                assert http(web, 'POST', '/test/cups-samsung')[0] == 204
                assert job.result()[0] == 502
            delay.unlink()
            assert marker not in log_text()
            assert http(web, 'POST', '/test/cups-canon')[0] == 204
            ready(True)
            status, _, body = submit()
            assert status == 200 and json.loads(body) == {'sent': True}, (status, body)
            assert log_text().count(marker) == 1
            jobs = records()['jobs']
            job = next(j['id'] for j in jobs if j['state'] == 'usb_sent')
            expected = hashlib.sha256(b'04a9:183b\nCanon\nG3010 series\n').digest()
            assert action({'action': 'confirm_cups_print', 'job': job, 'verdict': 'passed'}) == 200
            signed = struct.pack('<4sII32s', b'OPP1', 1, 2, expected)
            r,s = utils.decode_dss_signature(key.sign(signed, ec.ECDSA(hashes.SHA256())))
            wire = (signed+r.to_bytes(32,'big')+s.to_bytes(32,'big')).hex()
            assert action({'action': 'approve_cups_profile', 'id': expected.hex(), 'wire': wire}) == 200
            ready(True)  # signed local promotion is still disabled without independent consent
            assert authorize(5) == enrollment
            deadline = time.monotonic() + 24
            while time.monotonic() < deadline:
                code, _, body = api('devices')
                assert code == 200
                if any(t['kind'] == 'profile' and t['state'] == 'applied' for t in json.loads(body)['tasks']):
                    break
                time.sleep(0.2)
            else:
                raise AssertionError(body)
            ready(False)
            status, _, body = http(web, 'GET', '/api/usb-printer')
            assert status == 200 and json.loads(body)['driver'] == 'canon-g3010-ivec', body
            assert submit()[0] == 409
            assert http(web, 'POST', '/test/cups-mismatch')[0] == 204
            mismatch = ready(True)
            assert mismatch['reason'] == 'mismatch', mismatch
            assert http(web, 'GET', '/api/usb-printer')[0] == 200
            assert json.loads(http(web, 'GET', '/api/usb-printer')[2])['driver'] == 'generic-pcl5e'
            assert submit()[0] == 409 and submit('0'*32)[0] == 409
            status, _, body = submit(mismatch['ticket'])
            assert status == 200 and json.loads(body) == {'sent': True}, (status, body)
            assert log_text().count(marker) == 2
            assert json.loads(http(web, 'GET', '/api/usb-printer')[2])['driver'] == 'generic-pcl5e'
            assert http(web, 'POST', '/test/cups-samsung')[0] == 204
            ready(False)
            assert http(web, 'POST', '/test/cups-mismatch')[0] == 204
            current = ready(True)
            assert current['ticket'] != mismatch['ticket']
            assert submit(mismatch['ticket'])[0] == 409 and log_text().count(marker) == 2
            print('PASS reviewed mismatch: consent ticket, raw transport without replacing the local driver, same-model reconnect rejected')
            print('PASS CUPS fallback: reviewed identity, LAN ACL, PDF conversion transport, CRC, hot-swap rejection, receipt and signed local promotion')

        test_cloud_consent(web, log_text, exercise)


def test_cloud_ota(web, debug, log_text, folder, image, action, report, wait_for_view,
                   authorize, enrollment, rollback):
    def status():
        code, _, body = http(web, 'GET', '/update/status')
        assert code == 200, code
        return body.decode().splitlines()[:3]

    def wait_slot(expected):
        deadline = time.monotonic() + 90
        current = None
        while time.monotonic() < deadline:
            try:
                current = status()
                if current == expected:
                    return
            except (OSError, IncompleteRead):
                pass  # Connections close/reset while the emulator reboots.
            time.sleep(0.35)
        raise AssertionError(f'Cloud OTA did not reach {expected}; last={current}')

    version, slot, verify = status()
    assert slot == 'ota_0' and verify == 'valid', (version, slot, verify)
    other = 'ota_1'
    new, oldver, newver = next_qemu_image(image, version)
    next_version = newver.rstrip(b'\0').decode()
    original = [version, slot, 'valid']
    candidate = [next_version, other, 'valid']
    files = folder / 'ota' / 'esp32s3-n16r8'
    files.mkdir(parents=True)

    def stage(app, ver, scalar=1):
        package = signed_ota_manifest(app, ver, app[-32:], scalar) + app
        digest = hashlib.sha256(package).hexdigest()
        (files / (digest + '.espota')).write_bytes(package)
        return digest

    digest = stage(new, newver)
    task = {'action': 'ota', 'sha256': digest}
    assert action(task) == 400  # Diagnostic and profile consent are insufficient.
    assert authorize(7) == enrollment
    wait_for_view(lambda v: report(v).get('allowOta') and report(v).get('otaValid'))
    assert action({'action': 'ota', 'sha256': stage(image, oldver)}) == 400
    assert action({'action': 'ota', 'sha256': stage(new, newver, scalar=2)}) == 400

    def queue():
        seen = {t['id'] for t in wait_for_view(lambda v: True)['tasks']}
        assert action(task) == 200
        current = wait_for_view(lambda v: any(t['id'] not in seen for t in v['tasks']))
        created, = [t for t in current['tasks'] if t['id'] not in seen]
        assert created['kind'] == 'ota'
        return created['id']

    def terminal(task_id, state, expected_version):
        current = wait_for_view(lambda v: any(t['id'] == task_id and t['state'] == state
                                              for t in v['tasks']), timeout=90)
        r = report(current)
        assert r['result'] == {'id': task_id, 'state': state}, r
        assert r['otaValid'] and r['version'] == expected_version, r
        # A later normal poll clears the device receipt but must not add a
        # second terminal transition or change the stored result.
        after = wait_for_view(lambda v: report(v).get('result', True) is None)
        assert [t['state'] for t in after['tasks'] if t['id'] == task_id] == [state]
        assert [a['action'] for a in reversed(after['audit']) if a['task'] == task_id] == [
            'ota', 'dispatched', state]

    if not rollback:
        interrupt = folder / 'interrupt-download'
        interrupt.touch()
        try:
            failed_id = queue()
            terminal(failed_id, 'failed', version)
            failed = next(t for t in wait_for_view(lambda v: True)['tasks'] if t['id'] == failed_id)
            assert failed['failure'] == 'download', failed
            assert 0 < failed['received'] < failed['total'], failed
            assert status() == original
        finally:
            interrupt.unlink()
        print('PASS cloud OTA guards: separate consent, stale/untrusted packages, interrupted download leaves old slot valid')

    slow = folder / 'slow-download'
    if not rollback:
        slow.touch()
    started = len(log_text())
    task_id = queue()
    wait_for_view(lambda v: any(t['id'] == task_id and t['state'] == 'dispatched'
                                for t in v['tasks']))
    # Do not open more guest connections while resetting OpenEth. Wait on
    # UART for the new boot to restore the LAN listeners, then check via HTTP.
    deadline = time.monotonic() + 210
    while 'QEMU_SELFTEST ipp ready' not in log_text()[started:]:
        if time.monotonic() >= deadline:
            raise AssertionError('Cloud OTA did not boot back to ready')
        time.sleep(0.2)
    wait_slot([next_version, other, 'pending'])
    p = wait_for_view(lambda v: report(v).get('version') == next_version and not report(v)['otaValid'])
    assert [t['state'] for t in p['tasks'] if t['id'] == task_id] == ['dispatched']
    assert report(p)['result'] is None

    if rollback:
        assert http(debug, 'POST', '/reboot')[0] == 200  # This port forwards only to the emulator.
        terminal(task_id, 'rolled_back', version)
        assert status() == original
        print(f'PASS cloud OTA rollback: pending {other} -> {slot}/valid with rolled_back receipt')
    else:
        terminal(task_id, 'installed', next_version)
        slow.unlink()
        assert status() == candidate
        assert action(task) == 400  # No reinstall of the same numeric version.
        print(f'PASS cloud OTA install: download beyond 90 seconds, signed image, {slot} -> {other}/valid, installed receipt')


def test_printer_queues(web, air, wait_for):
    # QEMU user networking reaches these loopback-only host listeners at .2.
    # Fixtures are a white page and synthetic sink, not real printer jobs.
    url, authority = '/api/settings/printer-queues', 'qemu-bridge.local'
    media = 'application/x-espprint-settings'

    def get():
        code, _, data = http(web, 'GET', url, host=authority)
        assert code == 200, (code, data)
        return json.loads(data)

    data = get()
    assert data['maxNetwork'] == 4 and [q['id'] for q in data['queues']] == [1]
    assert 'generic-ipp-pwg' not in data['drivers']
    assert http(web, 'GET', url, host='not-the-bridge.example')[0] == 403

    def post(**values):
        fields = dict(token=data['token'], action='save', id=0, name='Receiving', host='192.168.4.2',
                      port=9100, driver='generic-pcl5e') | values
        return http(web, 'POST', url, urlencode(fields), media, authority)[0]

    def path(id):
        return f'/ipp/queues/{id}'

    def payload(listener):
        with listener.accept()[0] as conn:
            conn.settimeout(2)
            return b''.join(iter(lambda: conn.recv(8192), b''))

    with socket.socket() as first, socket.socket() as second:
        for listener in (first, second):
            listener.bind(('127.0.0.1', 0))
            listener.listen(2)
            listener.settimeout(2)
        port_a, port_b = [sock.getsockname()[1] for sock in (first, second)]
        assert post(token='0' * 32) == 400
        assert post(port=631) == 400
        assert post(port=port_a, driver='generic-ipp-pwg') == 400
        assert post(name='PCL "A"', port=port_a) == 200
        assert post(name='Duplicate', port=port_a) == 409
        assert post(name='PS B', port=port_b, driver='generic-ps') == 200
        a, b = get()['queues'][1:]
        assert a['name'] == 'PCL "A"' and b['name'] == 'PS B' and a['id'] != b['id']
        pa, pb = path(a['id']), path(b['id'])
        assert http(air, 'POST', path(9999), ipp_request(2, urf_page(8)), 'application/ipp')[0] == 404
        assert http(air, 'POST', '/ipp/queues/4294967297', ipp_request(0x000b), 'application/ipp')[0] == 404
        assert http(air, 'POST', pa, ipp_request(2, urf_page(8), pa), 'text/plain')[0] == 415
        assert ipp(air, 2, urf_page(8), pa, uri=pb)[0] == 0x0406
        assert ipp(air, 2, urf_page(8), uri=pb)[0] == 0x0406
        assert ipp(air, 0x000b, path=pa)[0] == 0 and ipp(air, 0x000b, path=pb)[0] == 0

        # First exercise the existing print ACL on a new destination.
        acl = '/api/settings/access'
        rules = {'token':data['token'], 'enabled':'1'}
        for i in range(12):
            rules.update({f'ip{i}':'', f'name{i}':'', f'print{i}':'0', f'scan{i}':'0'})
        rules.update(ip0='192.168.4.77', name0='Other device', print0='1')
        assert http(web, 'POST', acl, urlencode(rules), media, authority)[0] == 200
        assert http(air, 'POST', pa, ipp_request(2, urf_page(8), pa), 'application/ipp')[0] == 403
        assert http(web, 'POST', acl, urlencode(rules | {'enabled':'0'}), media, authority)[0] == 200

        # Retained Create-Job is isolated by queue; normal Print-Job then
        # sends to each target with a different printer language.
        code, reply = ipp(air, 5, path=pa)
        assert code == 0
        key = b'job-id\x00\x04'
        job = struct.unpack_from('!I', reply, reply.index(key) + len(key))[0]
        assert ipp(air, 8, path=pb, job_id=job)[0] == 0x0406
        assert ipp(air, 2, urf_page(8), pb)[0] == 0x0507
        assert ipp(air, 8, path=pa, job_id=job)[0] == 0
        assert ipp(air, 2, urf_page(8), pa)[0] == 0
        assert b'@PJL ENTER LANGUAGE = PCL' in payload(first)
        assert ipp(air, 2, urf_page(8), pb)[0] == 0
        assert b'%!PS-Adobe-3.0' in payload(second)
        assert ipp(air, 2, urf_page(24), path(1))[0] == 0
        wait_for('QEMU_JOB bytes=', 4)
        jobs = json.loads(http(web, 'GET', '/api/state')[2])['printer']['jobs']
        assert [j['queue'] for j in jobs[:3]] == [1, b['id'], a['id']], jobs
        assert http(web, 'GET', '/api/printer-target')[0] == 200
        assert json.loads(http(web, 'GET', '/api/printer-target')[2])['mode'] == 'usb'

        assert post(id=a['id'], name='Renamed', port=port_a) == 200
        assert get()['queues'][1]['id'] == a['id']
        assert post(id=a['id'], name='New driver', port=port_a, driver='generic-ps') == 200
        changed = get()['queues'][1]['id']
        assert changed > b['id']
        assert http(air, 'POST', pa, ipp_request(2, urf_page(8), pa), 'application/ipp')[0] == 404
        assert post(action='delete', id=changed, name='', host='', port='', driver='') == 200
        assert [q['id'] for q in get()['queues']] == [1, b['id']]
        assert post(name='Another', port=port_a) == 200
        assert get()['queues'][1]['id'] > changed
        assert post(name='Third', port=9101) == 200
        assert post(name='Fourth', port=9102) == 200
        assert len(get()['queues']) == 5
        assert post(name='Over limit', port=9103) == 409
    print('PASS multi-printer routing: USB and two RAW sinks, per-queue driver/ACL/jobs, stale IDs rejected')


def test_mac_acl(raw, air, web, wait_for):
    # Slirp's forwarded peer is .2; in this isolated test it isn't configured
    # as the guest's gateway. Resolve its real OpenEth neighbor (no stub).
    host, acl = 'qemu-bridge.local', '/api/settings/access'
    code, _, data = http(web, 'GET', acl, host=host)
    previous = json.loads(data)
    mac = previous['currentMac']
    assert previous['devices'][1] == {'mac':'02:12:34:56:78:9A', 'name':'Persisted MAC', 'print':False, 'scan':True}
    wait_for('QEMU_SETUP IPv6 MAC neighbor checks passed', 4)
    assert code == 200 and re.fullmatch(r'(?:[0-9A-F]{2}:){5}[0-9A-F]{2}', mac), mac
    rules = {'token':previous['token'], 'enabled':'1'}
    for i in range(12):
        rules.update({f'ip{i}':'', f'name{i}':'', f'print{i}':'0', f'scan{i}':'0'})

    def save(**changes):
        assert http(web, 'POST', acl, urlencode(rules | changes), 'application/x-espprint-settings', host)[0] == 200

    def scan_status():
        return http(web, 'GET', '/eSCL/ScannerCapabilities')[0]

    def print_status():
        return http(air, 'POST', '/ipp/print', ipp_request(0x000b), 'application/ipp')[0]

    rules.update(ip0=mac.lower().replace(':','-'), name0='QEMU MAC', print0='1')
    save()
    assert json.loads(http(web, 'GET', acl, host=host)[2])['devices'] == [
        {'mac':mac, 'name':'QEMU MAC', 'print':True, 'scan':False}]
    assert print_status() == 200 and ipp(web, 0x000b)[0] == 0
    assert scan_status() == 403
    payload = b'QEMU MAC ACL RAW fixture'
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.sendall(payload)
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    wait_for(f'QEMU_RAW bytes={len(payload)} crc32={zlib.crc32(payload):08x} abort=0', 10)
    save(print0='0', scan0='1')
    assert print_status() == 403 and scan_status() == 200
    assert http(web, 'GET', '/scan/stream.jpg?paper=card&dpi=150')[2].endswith(b'\xff\xd9')
    save(ip0='02:00:00:00:00:DE', ip1='192.168.4.2', name1='Existing IP', scan1='1')
    assert print_status() == 403 and scan_status() == 200
    save(ip0='02:00:00:00:00:DE')
    assert print_status() == 403 and scan_status() == 403
    save(enabled='0')
    assert print_status() == 200 and scan_status() == 200
    print('PASS MAC ACL: OpenEth ARP, current device, mixed rules, IPP/RAW/eSCL/web permissions and fail closed')


def test_access(raw, air, web, wait_for, access):
    printing = access == 'print'
    scanning = access == 'scan'
    if printing:
        status, attrs = ipp(air, 2, urf_page(24))
        assert status == 0 and b'job-completed-successfully' in attrs
        wait_for('QEMU_JOB bytes=', 10)
        assert ipp(web, 0x000b)[0] == 0
    else:
        for port in (air, web):
            for path in ('/ipp/print', '/'):
                status, _, reply = http(port, 'POST', path, ipp_request(2, urf_page(24)), 'application/ipp',
                                        extra_headers={'X-Forwarded-For': '192.168.4.77'})
                assert status == 403 and reply == b'device access is not allowed', (status, reply)
        with socket.create_connection(('127.0.0.1', air), timeout=10) as client:
            client.sendall(b'POST /ipp/print HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4096\r\nExpect: 100-continue\r\n\r\n')
            with client.makefile('rb') as response:
                assert response.readline().startswith(b'HTTP/1.1 403 ')
    data = b'QEMU access control RAW fixture'
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        try:
            client.sendall(data)
            client.shutdown(socket.SHUT_WR)
            # Slirp may forward a guest reset as EOF. The backend log below
            # distinguishes a denied connection from a successful job.
            assert client.recv(1) == b''
        except ConnectionResetError:
            assert not printing
    if printing:
        wait_for(f'QEMU_RAW bytes={len(data)} crc32={zlib.crc32(data):08x} abort=0', 10)
    scan_url = '/scan/stream.jpg?paper=card&dpi=150'
    settings = b'<ScanSettings><XResolution>75</XResolution><Width>384</Width><Height>256</Height></ScanSettings>'
    if scanning:
        code, _, jpeg = http(web, 'GET', scan_url)
        assert code == 200 and jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9'), code
        code, headers, _ = http(web, 'POST', '/eSCL/ScanJobs', settings)
        assert code == 201, code
        code, _, jpeg = http(web, 'GET', headers['Location'] + '/NextDocument')
        assert code == 200 and jpeg.startswith(b'\xff\xd8') and jpeg.endswith(b'\xff\xd9'), code
    else:
        for method, path, body in [('GET', scan_url, None), ('GET', '/scan/last.jpg', None),
                                   ('POST', '/scan/last', b''), ('GET', '/eSCL/ScannerCapabilities', None),
                                   ('POST', '/eSCL/ScanJobs', settings)]:
            assert http(web, method, path, body)[0] == 403
    log = wait_for('QEMU_SELFTEST ipp ready', 1)
    if not printing:
        assert 'QEMU_RAW begin' not in log and 'QEMU_JOB bytes=' not in log
    print(f'PASS device access ({access}): peer-based IPP/AirPrint, RAW and web/eSCL enforcement')


def next_qemu_image(image, version):
    # Change only the version in the synthetic app descriptor and repair its
    # ESP image checksum and digest. Never mutate a hardware candidate.
    assert image[288:].startswith(b'ESPPRINT/QEMU/1\0')
    assert hashlib.sha256(image[:-32]).digest() == image[-32:]
    new = bytearray(image)
    oldver = new[48:80]
    assert oldver.rstrip(b'\0').decode() == version
    numbers = list(map(int, version.split('-')[0].split('.')))
    numbers[2] += 1
    newver = ('.'.join(map(str, numbers)) + '-qemu-test').encode().ljust(32, b'\0')
    new[48:80] = newver
    for a, b in zip(oldver, newver):
        new[-33] ^= a ^ b
    new[-32:] = hashlib.sha256(new[:-32]).digest()
    return new, oldver, newver


def signed_ota_manifest(data, ver, digest, scalar=1):
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    header = b'ESPSIGN1' + ver + struct.pack('<I', len(data)) + digest
    sig = ec.derive_private_key(scalar, ec.SECP256R1()).sign(header, ec.ECDSA(hashes.SHA256()))
    return header + b''.join(x.to_bytes(32, 'big') for x in utils.decode_dss_signature(sig))


def test_ota(raw, web, debug, image, real_image, log_text, temp_dir, rollback=False):
    ctype = 'application/octet-stream'
    profile_at = 32 + 256
    assert image[profile_at:].startswith(b'ESPPRINT/QEMU/1\0')
    assert real_image[profile_at:].startswith(b'ESPPRINT/N16R8/1\0')

    def state():
        status, _, body = http(web, 'GET', '/update/status')
        assert status == 200, status
        return body.decode().splitlines()

    def arm():
        start = len(log_text())
        assert http(web, 'POST', '/test/ota-arm')[0] == 204
        for _ in range(30):
            match = re.search(r'OTA one-time code: (\d{8})', log_text()[start:])
            if match:
                time.sleep(0.2)  # let the emulated TCP close complete before opening the upload
                return match[1].encode()
            time.sleep(0.1)
        raise AssertionError('missing OTP on test UART')

    def upload(code, data, path="/update"):
        # Prevent floods on OpenEth's small emulated receive ring, especially
        # immediately after a guest reboot. Still exercise a real HTTP stream.
        if len(data) <= 4096:
            return http(web, 'POST', path, code + data, ctype)[0]
        conn = HTTPConnection('127.0.0.1', web, timeout=40)
        try:
            conn.connect()
            conn.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            conn.putrequest('POST', path)
            conn.putheader('Content-Type', ctype)
            conn.putheader('Content-Length', len(code) + len(data))
            conn.putheader('Connection', 'close')
            conn.putheader('Expect', '100-continue')
            conn.endheaders()
            interim = bytearray()
            while not interim.endswith(b'\r\n\r\n'):
                byte = conn.sock.recv(1)
                if not byte or len(interim) > 512:
                    raise ConnectionError('emulated server did not send 100 Continue')
                interim.extend(byte)
            assert interim.startswith(b'HTTP/1.1 100 '), interim
            conn.send(code)
            try:
                for i in range(0, len(data), 1024):
                    conn.send(data[i:i + 1024])
                    time.sleep(0.006)
            except ConnectionResetError as err:
                raise ConnectionError(f'OpenEth reset after {i} image bytes') from err
            response = conn.getresponse()
            response.read()
            return response.status
        finally:
            conn.close()

    def wait_slot(slot, verify, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            try:
                current = state()
                if current[1] == slot and current[2] == verify:
                    return
            except OSError:
                pass
            time.sleep(0.3)
        raise AssertionError(f'OTA did not reach {slot}/{verify}')

    code, headers, page = http(web, 'GET', '/update')
    assert code == 200 and b'lang="zh-CN"' in page and '固件更新' in page.decode('utf-8')
    assert b'<script src=' not in page and b'rel="stylesheet"' not in page and b'@OTA_' not in page
    assert b'<noscript>' in page
    for tag in ('style', 'script'):
        inline = re.findall(rb'<' + tag.encode() + rb'>(.*?)</' + tag.encode() + rb'>', page, re.S)
        assert len(inline) == 1, tag
        digest = base64.b64encode(hashlib.sha256(inline[0]).digest()).decode('ascii')
        assert f"{tag}-src 'sha256-{digest}'" in headers['Content-Security-Policy'], tag
    script = inline[0]
    assert '等待确认' in script.decode('utf-8') and '设备已确认新固件' in script.decode('utf-8')
    assert "'unsafe-inline'" not in headers['Content-Security-Policy']
    if node := shutil.which('node'):
        js = temp_dir / 'update.js'
        js.write_bytes(script)
        subprocess.run([node, '--check', str(js)], check=True)
    version, slot, _, guard = state()
    assert guard == 'locked' and slot in ('ota_0', 'ota_1')
    other = 'ota_1' if slot == 'ota_0' else 'ota_0'
    if rollback:
        status = upload(arm(), image)
        assert status == 202, status
        wait_slot(other, 'pending', 80)
        assert http(debug, 'POST', '/reboot')[0] == 200
        wait_slot(slot, 'valid', 80)
        print(f'PASS web OTA bootloader rollback after early reboot: {other} -> {slot}')
        return

    assert upload(b'12345678', image[:4096]) == 403
    assert http(web, 'POST', '/update', b'not-firmware')[0] == 415
    code = arm()
    wrong = b'11111111' if code != b'11111111' else b'22222222'
    for _ in range(5):
        assert upload(wrong, image[:4096]) == 403
    assert state()[3] == 'locked'
    assert upload(code, image[:4096]) == 403
    assert upload(arm(), real_image[:4096]) == 400
    assert upload(arm(), bytes(4096)) == 400
    assert state()[1] == slot

    code = arm()
    raw_start = log_text().count('QEMU_RAW begin')
    with socket.create_connection(('127.0.0.1', raw), timeout=5) as job:
        job.sendall(b'test-ota-usb-gate')
        for _ in range(100):
            if log_text().count('QEMU_RAW begin') > raw_start:
                break
            time.sleep(0.05)
        assert upload(code, image[:4096]) == 409
        job.shutdown(socket.SHUT_WR)
        assert job.recv(1) == b''

    # A real HTTP interruption, with a valid header already received by the OTA writer.
    code = arm()
    with socket.create_connection(('127.0.0.1', web), timeout=25) as sock:
        sock.sendall((f'POST /update HTTP/1.1\r\nHost: localhost\r\n'
                      f'Content-Type: {ctype}\r\nContent-Length: {len(image) + len(code)}\r\n'
                      'Connection: close\r\n\r\n').encode() + code + image[:8192])
        sock.shutdown(socket.SHUT_WR)
        assert sock.recv(512).startswith(b'HTTP/1.1 400')
    after = state()
    assert after[1] == slot and after[3] == 'locked'
    damaged = image[:-1] + bytes([image[-1] ^ 1])
    assert upload(arm(), damaged) == 400
    assert state()[0:2] == [version, slot]
    print('PASS web OTA guards: locked, wrong code, profile, busy, short upload and corrupt hash')

    new, oldver, newver = next_qemu_image(image, version)
    manifest = signed_ota_manifest
    route='/update/signed'
    # Refuse unsigned/untrusted/old before accepting image data. Also verify
    # that an otherwise valid image cannot be substituted for the signed digest.
    chunk = new[:4096]
    assert upload(manifest(chunk,newver,new[-32:],2),chunk,route)==403
    assert upload(manifest(chunk,oldver,new[-32:]),chunk,route)==403
    assert upload(manifest(chunk,newver,new[-32:]),image[:4096],route)==400
    assert upload(manifest(new,newver,bytes(32)),new,route)==400
    assert state()[:2]==[version,slot]
    status = upload(manifest(new,newver,new[-32:]),new,route)
    assert status == 202, (status,state())
    wait_slot(other,'pending',80)
    wait_slot(other,'valid',65)
    assert state()[0].encode()==newver.rstrip(b'\0')
    assert upload(manifest(chunk,newver,new[-32:]),chunk,route)==403
    print(f'PASS signed web OTA without UART: wrong signer, replay, substitution, validated update and confirmation {slot} -> {other}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('qemu', help='path to Espressif qemu-system-xtensa')
    parser.add_argument('--build', default=ROOT / 'build-qemu', type=Path)
    parser.add_argument('--check-timeout', action='store_true', help='also exercise the 30-second RAW idle timeout')
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument('--brother-scan', action='store_true', help='run the 7470D landscape print and scan regressions')
    profile.add_argument('--expected-brother-prn', type=Path, help='host brother-blank-300.prn; tests the 7360 profile')
    profile.add_argument('--expected-7470d-prn', type=Path, help='host brother-7470d-blank-300.prn; tests the 7470D profile')
    profile.add_argument('--provisioning', action='store_true', help='exercise the setup portal on emulated Ethernet')
    profile.add_argument('--hp1020', action='store_true', help='exercise the emulated HP LaserJet 1020 profile')
    profile.add_argument('--lbp3000', action='store_true', help='exercise the emulated Canon LBP3000 CAPT profile')
    profile.add_argument('--g3810', action='store_true', help='exercise the synthetic Canon G3810 print/scan identity')
    profile.add_argument('--hp126', action='store_true', help='exercise the synthetic HP M125/M126 identity')
    parser.add_argument('--hp126-fixture', type=Path, help='A4 output from bjl_host hp126-sample')
    profile.add_argument('--hp154', action='store_true', help='exercise the synthetic HP Color LaserJet M154 identity')
    profile.add_argument('--ml1915', action='store_true', help='exercise the synthetic Samsung ML-1915 identity')
    parser.add_argument('--ml1915-fixture', type=Path, help='send a verified native A4 QPDL capture over RAW 9100')
    parser.add_argument('--lbp3000-output', type=Path, help='write the captured synthetic CAPT job')
    parser.add_argument('--lbp3000-decoder', type=Path, help='verify pages with the external Hi-SCoA decoder wrapper')
    parser.add_argument('--hp1020-output', type=Path, help='optional capture path for the synthetic HP IPP job')
    parser.add_argument('--hp1020-jbgtopbm', type=Path, help='independently decode HP 1020 captures using JBIG-KIT')
    parser.add_argument('--access', choices=['off', 'print', 'scan', 'deny'], default='off',
                        help='provisioning ACL scenario, default off')
    parser.add_argument('--cloud', action='store_true', help='exercise the dedicated local cloud build')
    parser.add_argument('--cloud-cups-fixture', type=Path, help='exercise fallback using prior CUPS-generated Canon bytes (requires --cloud)')
    parser.add_argument('--lan-admin', action='store_true', help='exercise private setup and LAN admin (QEMU admin fixture)')
    parser.add_argument('--cloud-driver', action='store_true', help='signed interactive cloud driver fixture')
    parser.add_argument('--cloud-auto', action='store_true', help='exercise automatic discovery and one-step admin approval')
    parser.add_argument('--cloud-rollback', action='store_true', help='exercise early reboot instead of confirming cloud OTA')
    parser.add_argument('--mac-acl', action='store_true', help='exercise a directly reachable MAC on OpenEth')
    parser.add_argument('--ota', type=Path, metavar='HARDWARE_APP',
                        help='test web OTA using this real-board app only as a wrong-profile fixture')
    parser.add_argument('--ota-rollback', action='store_true', help='test an early reboot instead of confirming an OTA')
    args = parser.parse_args()
    if args.brother_scan and (args.ota or args.check_timeout or not __debug__):
        parser.error('Brother scan checks require assertions enabled and run without OTA/RAW tests')
    if (args.hp1020_output or args.hp1020_jbgtopbm) and not args.hp1020:
        parser.error('--hp1020-output and --hp1020-jbgtopbm require --hp1020')
    if (args.lbp3000_output or args.lbp3000_decoder) and not args.lbp3000:
        parser.error('--lbp3000-output and --lbp3000-decoder require --lbp3000')
    if args.ml1915_fixture and not args.ml1915:
        parser.error('--ml1915-fixture requires --ml1915')
    if args.hp126 and (not args.hp126_fixture or not args.hp126_fixture.is_file()):
        parser.error('--hp126 needs --hp126-fixture with the native A4 sample')
    if (args.hp1020 or args.lbp3000 or args.ml1915 or args.hp154 or args.g3810 or args.hp126) and (args.ota or args.check_timeout):
        parser.error('specialized printer profiles do not run OTA or the generic RAW timeout suite')
    if args.ota_rollback and not args.ota:
        parser.error('--ota-rollback requires --ota HARDWARE_APP')
    if args.access != 'off' and not args.provisioning:
        parser.error('--access requires --provisioning')
    if args.mac_acl and (not args.provisioning or args.access != 'off'):
        parser.error('--mac-acl requires --provisioning and no --access scenario')
    if args.lan_admin and not args.cloud:
        parser.error('--lan-admin requires --cloud and the admin QEMU fixture')
    if args.cloud and (not args.provisioning or args.mac_acl or args.access != 'off' or args.check_timeout):
        parser.error('--cloud requires plain --provisioning with the dedicated cloud build')
    if args.cloud_driver and (not args.cloud_cups_fixture or args.cloud_auto):
        parser.error('--cloud-driver needs --cloud-cups-fixture without --cloud-auto')
    if args.cloud_cups_fixture and (not args.cloud or args.cloud_rollback or not args.cloud_cups_fixture.is_file()):
        parser.error('--cloud-cups-fixture requires --cloud, an existing capture and no --cloud-rollback')
    if args.cloud_auto and (not args.cloud or args.cloud_rollback):
        parser.error('--cloud-auto requires --cloud without rollback')
    if args.cloud_rollback and not args.cloud:
        parser.error('--cloud-rollback requires --cloud')
    if args.ota and args.provisioning:
        parser.error('--ota requires the non-provisioning QEMU image')
    expected_prn = args.expected_7470d_prn or args.expected_brother_prn
    model, language = ((b'Brother MFC-7470D', 'PostScript') if args.expected_7470d_prn
                       else (b'Brother MFC-7360 series', 'HBP') if args.expected_brother_prn
                       else (b'Canon MG2500', None) if args.provisioning else (None, None))
    build = args.build.resolve(strict=True)
    if (b'QEMU_CLOUD loopback fixture enabled' in (build / 'usb_host_probe.bin').read_bytes()) != args.cloud:
        parser.error('use --cloud only with the PRINTSERVER_QEMU_CLOUD_TEST image')
    raw, air, web, debug, portal = ports(5)
    with tempfile.TemporaryDirectory(prefix='esp32-print-smoke-') as tmp:
        dest = Path(tmp)
        flash = dest / 'flash.bin'
        log = dest / 'serial.log'
        subprocess.run([sys.executable, '-m', 'esptool', '--chip', 'esp32s3', 'merge-bin',
                        '--pad-to-size', '16MB', '-o', str(flash), '@flash_args'], cwd=build, check=True)
        guest = ('192.168.4.50' if args.access == 'off' else '192.168.4.1') if args.provisioning else ''
        net = ',net=192.168.4.0/24,dhcpstart=192.168.4.1' if args.provisioning else ''
        nic = f'user,model=open_eth{net},hostfwd=tcp:127.0.0.1:{raw}-{guest}:9100,'
        nic += f'hostfwd=tcp:127.0.0.1:{air}-{guest}:631,hostfwd=tcp:127.0.0.1:{web}-{guest}:80'
        if args.provisioning:
            nic += f',hostfwd=tcp:127.0.0.1:{portal}-192.168.4.1:8080'
        if args.ota_rollback or args.cloud or args.brother_scan:
            nic += f',hostfwd=tcp:127.0.0.1:{debug}-{guest}:8080'
        with (dest / 'qemu.log').open('w+b') as err:
            # The 128-line LBP3000 encoder requires the S3's external RAM.
            memory = ['-m', '8M'] if args.lbp3000 else []
            qemu = subprocess.Popen([args.qemu, '-nographic', '-machine', 'esp32s3', *memory, '-drive',
                                     f'file={flash},if=mtd,format=raw', '-nic', nic,
                                     '-serial', 'file:' + str(log), '-monitor', 'none'],
                                    stdin=subprocess.DEVNULL, stdout=err, stderr=err,
                                    creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            def log_text():
                return log.read_text('utf-8', errors='replace') if log.exists() else ''

            def wait_for(marker, seconds, occurrences=1):
                deadline = time.monotonic() + seconds
                while time.monotonic() < deadline and qemu.poll() is None:
                    text = log_text()
                    if text.count(marker) >= occurrences:
                        return text
                    if any(msg in text for msg in ('Guru Meditation', 'abort() was called', 'no IP address')):
                        break
                    time.sleep(0.10)
                raise RuntimeError(f'QEMU did not report: {marker}')

            try:
                if args.lan_admin:
                    test_admin_setup(portal, web, air, debug, wait_for)
                    return
                if args.provisioning:
                    test_setup(portal, web, air, wait_for, args.access, args.mac_acl)
                else:
                    wait_for('QEMU_SELFTEST ipp ready', 120)
                if args.brother_scan:
                    check_led(web, True)
                    check_print_quality(web, air, 600, 300)
                    # The client explicitly sends a 600 dpi URF despite the 300 dpi default.
                    check_7470d_landscape(web, air, wait_for)
                    check_job_snapshot(web, air)
                    check_web_scan(web, wait_for)
                    # Reboot the simulated board while its flash device remains attached.
                    assert http(debug, 'POST', '/reboot')[0] == 200
                    wait_for('QEMU_SELFTEST ipp ready', 120, occurrences=2)
                    check_led(web, False)
                    check_print_quality(web, air, 300, 600)
                    return
                check_web_connection_timeouts(web, air)
                if args.cloud_driver:
                    test_cloud_driver(web, air, log_text, dest, args.cloud_cups_fixture)
                elif args.cloud_auto:
                    test_cloud_auto(web, debug, log_text, dest, args.cloud_cups_fixture)
                elif args.cloud_cups_fixture:
                    wait_for('QEMU_CLOUD loopback fixture enabled', 2)
                    test_cloud_cups(web, log_text, dest, args.cloud_cups_fixture)
                elif args.cloud:
                    wait_for('QEMU_CLOUD loopback fixture enabled', 2)
                    test_cloud_protocol(web, debug, log_text, dest, (build / 'usb_host_probe.bin').read_bytes(),
                                        rollback=args.cloud_rollback)
                elif args.hp1020:
                    check_hp1020(raw, air, web, wait_for, args.hp1020_output, args.hp1020_jbgtopbm)
                elif args.lbp3000:
                    check_lbp3000(raw, air, web, wait_for, args.lbp3000_output, args.lbp3000_decoder)
                elif args.g3810:
                    check_g3810(raw, air, web, wait_for)
                elif args.hp126:
                    check_hp126(raw, air, web, wait_for, args.hp126_fixture)
                elif args.hp154:
                    check_hp154(air, web, wait_for)
                elif args.ml1915:
                    check_ml1915(raw, air, web, wait_for, args.ml1915_fixture)
                elif args.mac_acl:
                    test_mac_acl(raw, air, web, wait_for)
                elif args.access != 'off':
                    test_access(raw, air, web, wait_for, args.access)
                else:
                    test(raw, air, web, wait_for, args.check_timeout, expected_prn, model, language)
                    if args.provisioning:
                        test_printer_queues(web, air, wait_for)
                        test_lan_settings(web, air, wait_for)
                        test_cloud_consent(web, log_text)
                if args.ota:
                    test_ota(raw, web, debug, (build / 'usb_host_probe.bin').read_bytes(),
                             args.ota.read_bytes(), log_text, dest, rollback=args.ota_rollback)
            except Exception:
                err.seek(0)
                print(err.read().decode('utf-8', errors='replace'), file=sys.stderr)
                print(re.sub(r'OTA one-time code: \d{8}', 'OTA one-time code: [redacted]', log_text())[-7000:], file=sys.stderr)
                print(f'QEMU exit status before cleanup: {qemu.poll()}', file=sys.stderr)
                raise
            finally:
                if qemu.poll() is None:
                    qemu.terminate()
                qemu.wait(timeout=10)


if __name__ == '__main__':
    main()
