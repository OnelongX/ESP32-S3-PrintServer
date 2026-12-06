"""End-to-end QEMU smoke test for RAW, IPP, and web/eSCL scanning."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from http.client import HTTPConnection, HTTPResponse
from pathlib import Path
import json
import os
import re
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
    conn = HTTPConnection('127.0.0.1', port, timeout=35)
    try:
        headers = {'Content-Type': ctype, 'Connection': 'close'}
        if host is not None:
            headers['Host'] = host
        headers.update(extra_headers or {})
        conn.request(method, path, body, headers)
        r = conn.getresponse()
        return r.status, dict(r.getheaders()), r.read()
    finally:
        conn.close()


def ipp_request(op, doc=None, path="/ipp/print", job_id=None):
    def field(tag, name, data):
        return bytes([tag]) + struct.pack('!H', len(name)) + name + struct.pack('!H', len(data)) + data
    fields = [field(0x47, b'attributes-charset', b'utf-8'),
              field(0x48, b'attributes-natural-language', b'en'),
              field(0x45, b'printer-uri', b'ipp://localhost' + path.encode())]
    if job_id is not None:
        fields.append(field(0x21, b'job-id', struct.pack('!I', job_id)))
    if doc is not None:
        fields.append(field(0x49, b'document-format', b'image/urf'))
    return struct.pack('!BBHI', 1, 1, op, 42) + b'\x01' + b''.join(fields) + b'\x03' + (doc or b'')


def ipp(port, op, doc=None, path='/ipp/print', uri=None, job_id=None):
    status, _, reply = http(port, 'POST', path, ipp_request(op, doc, uri or path, job_id), 'application/ipp')
    assert status == 200 and len(reply) >= 9, (status, reply[:100])
    assert struct.unpack_from('!I', reply, 4)[0] == 42, reply[:8]
    return struct.unpack_from('!H', reply, 2)[0], reply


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


def urf_page(depth):
    # One synthetic A4 page with a white run repeated up to 256 times per group.
    repeats = [256] * (3508 // 256) + [3508 % 256]
    doc = b'UNIRAST\0' + struct.pack('!I', 1) + bytes([depth]) + bytes(11)
    doc += struct.pack('!III', 2480, 3508, 300) + bytes(8)
    doc += b''.join(bytes([n - 1, 128]) for n in repeats)
    return doc


def test_printer_fw_slot(web):
    # QEMU's generic profile has no physical USB device; use inert fixture
    # bytes to test the actual HTTP/flash path, never an HP binary.
    url = '/api/printer-fw'
    data = b'ONEPRINT-TEST-ONLY' * 100

    def upload(pid='', name='fixture.dl'):
        query = urlencode({'name': name, **({'pid': pid} if pid else {})})
        status, _, body = http(web, 'POST', f'{url}?{query}', data, 'application/octet-stream')
        return status, json.loads(body)

    status, headers, body = http(web, 'GET', url)
    state = json.loads(body)
    assert status == 200 and headers.get('Cache-Control') == 'no-store'
    assert state['supported'] and not state['stored'] and not state['usb_connected']
    assert state['usb_pid'] == 0 and len(state['models']) == 10
    assert {model['pid'] for model in state['models']} >= {0x2b17, 0x4117, 0x3d17}
    assert http(web, 'POST', url + '?pid=2b17', data, 'text/plain')[0] == 415
    for invalid in ('', '0000', '02b17', '2b17tail', 'ffff'):
        assert upload(invalid) == (400, {'error': 'model_required'})
    # A quote-heavy maximum length name also exercises JSON buffer bounds.
    fname = '"' * 22 + 'a' * 25
    status, state = upload('2b17', fname)
    assert status == 200 and state['stored'] and state['pid'] == 0x2b17, (status, state)
    assert state['size'] == len(data) and state['crc32'] == f'{zlib.crc32(data):08x}'
    assert state['name'] == fname and not state['legacy_unbound']
    assert state['last_upload'] == 'idle'  # flash save is not USB success
    assert upload('ffff') == (400, {'error': 'model_required'})
    assert json.loads(http(web, 'GET', url)[2])['pid'] == 0x2b17
    status, _, body = http(web, 'DELETE', url)
    assert status == 200 and not json.loads(body)['stored']
    print('PASS HP slot HTTP/flash: reject wildcard and invalid binding, store model, preserve on invalid upload, clear')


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
    def wait_setup(marker, limit=8):
        until = time.monotonic() + limit
        while time.monotonic() < until:
            code, _, current = http(web, 'GET', '/', host=ap)
            if code == 200 and marker in current:
                return current
            time.sleep(0.15)
        raise AssertionError(f'missing setup page marker {marker!r}')

    page = wait_setup(b'<div class=nets>')
    assert b'lang=zh-CN' in page
    values = re.findall(rb'type=radio name=ssid required value="([^"]+)">', page)
    assert values == [b'QEMU &amp; WiFi', b'Cafe &lt;Guest&gt;', b'Studio &quot;2F&quot;'], values
    assert b'Cafe <Guest>' not in page and print_mode in page and b'href=/network' in page
    assert b'<option value=dhcp selected>' in page and page.endswith(b'</html>')
    token = re.search(rb'name=token value=([a-f0-9]{32})', page).group(1).decode()
    ctype = 'application/x-www-form-urlencoded'
    assert b'href=/manage' in page
    assert http(web, 'GET', '/manual', host=ap)[2].count(b'<input id=ssid') == 1
    assert http(web, 'GET', '/manual', host='not-the-ap.example')[0] == 403
    def refresh(csrf=token, host=ap):
        return http(web, 'POST', '/rescan', urlencode({'token': csrf}), ctype, host)[0]
    assert refresh('0' * 32) == 403 and refresh(host='not-the-ap.example') == 403
    assert refresh() == 303
    wait_setup('没有找到可用网络'.encode())
    time.sleep(5.1)  # per-portal RF refresh rate limit
    assert refresh() == 303
    wait_setup('搜索没有完成'.encode())
    time.sleep(5.1)
    assert refresh() == 303
    wait_setup(b'QEMU &amp; WiFi')
    print('PASS Wi-Fi picker: sorted/deduplicated/escaped SSIDs, manual entry, empty/error/refresh and CSRF')
    assert http(web, 'GET', '/manage', host='not-the-ap.example')[0] == 403
    status, headers, manager = http(web, 'GET', '/manage', host=ap)
    assert status == 200 and headers.get('Cache-Control') == 'no-store'
    assert b'name=current' in manager and b'name=replacement' in manager and b'12345678' not in manager
    assert re.search(rb'name=token value=([a-f0-9]{32})', manager).group(1).decode() == token

    def change(current, new, confirmation=None, csrf=token, host=ap, media=ctype):
        body = urlencode({'current': current, 'replacement': new,
                          'confirm': new if confirmation is None else confirmation, 'token': csrf})
        status, _, response = http(web, 'POST', '/manage', body, media, host)
        assert current.encode() not in response and new.encode() not in response
        return status

    assert change('12345678', 'another&pass', host='not-the-ap.example') == 403
    assert change('12345678', 'another&pass', csrf='00' * 16) == 400
    assert change('12345678', 'another&pass', media='text/plain') == 415
    assert change('12345678', 'another&pass', 'notthesame') == 400
    assert change('wrong-key', 'another&pass') == 403
    assert change('12345678', 'another&pass') == 200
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
        from html import unescape
        body = urlencode({'ssid': unescape(values[0].decode()), 'password': password, 'token': csrf})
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
    status, _, page = http(lan_web, 'GET', '/')
    assert status == 200 and b'name=token' not in page, status
    assert http(lan_web, 'GET', '/manage')[0] == 404
    assert http(lan_web, 'GET', '/network')[0] == 404
    assert http(lan_web, 'POST', '/rescan', urlencode({'token': token}), ctype)[0] == 404
    assert http(lan_web, 'GET', '/access')[0] == 404
    assert http(lan_web, 'POST', '/access', 'token=' + token, ctype)[0] == 404
    assert http(lan_web, 'POST', '/resume', 'token=' + token, ctype)[0] == 404
    state = json.loads(http(lan_web, 'GET', '/api/state')[2])
    assert state['access'] == {'enabled': access != 'off', 'count': len(rule)}, state['access']
    if access == 'off':
        assert state['printer']['name'] == name
        status, attrs = ipp(air, 0x000b)
        assert status == 0 and name.encode() in attrs
        print('PASS Wi-Fi setup: legacy DHCP, static addressing and DNS, no password reentry, NVS, new IP and IPP name')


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

    code, _, page = http(web, 'GET', '/update')
    assert code == 200 and b'lang=zh-CN' in page and '固件更新' in page.decode('utf-8')
    status, _, script = http(web, 'GET', '/update.js')
    assert status == 200
    assert '等待确认' in script.decode('utf-8') and '更新状态未知' in script.decode('utf-8')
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

    # Change the synthetic app descriptor only, repair its ESP image checksum and hash.
    # The known QEMU signing key is never present in a hardware build.
    import hashlib
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    new = bytearray(image)
    oldver = new[48:80]
    numbers = list(map(int, version.split('-')[0].split('.')))
    numbers[2] += 1
    newver = ('.'.join(map(str,numbers))+'-qemu-test').encode().ljust(32,b'\0')
    new[48:80] = newver
    for a,b in zip(oldver,newver): new[-33] ^= a ^ b
    new[-32:] = hashlib.sha256(new[:-32]).digest()
    def manifest(data, ver, digest, scalar=1):
        h = b'ESPSIGN1'+ver+struct.pack('<I',len(data))+digest
        sig = ec.derive_private_key(scalar,ec.SECP256R1()).sign(h,ec.ECDSA(hashes.SHA256()))
        return h+b''.join(x.to_bytes(32,'big') for x in utils.decode_dss_signature(sig))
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
    parser.add_argument('--hp-slot', action='store_true', help='test HP firmware slot with inert bytes (no LAN token)')
    parser.add_argument('--check-timeout', action='store_true', help='also exercise the 30-second RAW idle timeout')
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument('--expected-brother-prn', type=Path, help='host brother-blank-300.prn; tests the 7360 profile')
    profile.add_argument('--expected-7470d-prn', type=Path, help='host brother-7470d-blank-300.prn; tests the 7470D profile')
    profile.add_argument('--provisioning', action='store_true', help='exercise the setup portal on emulated Ethernet')
    parser.add_argument('--access', choices=['off', 'print', 'scan', 'deny'], default='off',
                        help='provisioning ACL scenario, default off')
    parser.add_argument('--mac-acl', action='store_true', help='exercise a directly reachable MAC on OpenEth')
    parser.add_argument('--ota', type=Path, metavar='HARDWARE_APP',
                        help='test web OTA using this real-board app only as a wrong-profile fixture')
    parser.add_argument('--ota-rollback', action='store_true', help='test an early reboot instead of confirming an OTA')
    args = parser.parse_args()
    if args.ota_rollback and not args.ota:
        parser.error('--ota-rollback requires --ota HARDWARE_APP')
    if args.access != 'off' and not args.provisioning:
        parser.error('--access requires --provisioning')
    if args.mac_acl and (not args.provisioning or args.access != 'off'):
        parser.error('--mac-acl requires --provisioning and no --access scenario')
    if args.ota and args.provisioning:
        parser.error('--ota requires the non-provisioning QEMU image')
    expected_prn = args.expected_7470d_prn or args.expected_brother_prn
    model, language = ((b'Brother MFC-7470D', 'PostScript') if args.expected_7470d_prn
                       else (b'Brother MFC-7360 series', 'HBP') if args.expected_brother_prn
                       else (b'Canon MG2500', None) if args.provisioning else (None, None))
    build = args.build.resolve(strict=True)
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
            nic += f',hostfwd=tcp:127.0.0.1:{portal}-192.168.4.1:80'
        if args.ota_rollback:
            nic += f',hostfwd=tcp:127.0.0.1:{debug}-:8080'
        with (dest / 'qemu.log').open('w+b') as err:
            qemu = subprocess.Popen([args.qemu, '-nographic', '-machine', 'esp32s3', '-drive',
                                     f'file={flash},if=mtd,format=raw', '-nic', nic,
                                     '-serial', 'file:' + str(log), '-monitor', 'none'],
                                    stdin=subprocess.DEVNULL, stdout=err, stderr=err,
                                    creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            def log_text():
                return log.read_text('utf-8', errors='replace') if log.exists() else ''

            def wait_for(marker, seconds):
                deadline = time.monotonic() + seconds
                while time.monotonic() < deadline and qemu.poll() is None:
                    text = log_text()
                    if marker in text:
                        return text
                    if any(msg in text for msg in ('Guru Meditation', 'abort() was called', 'no IP address')):
                        break
                    time.sleep(0.10)
                raise RuntimeError(f'QEMU did not report: {marker}')

            try:
                if args.provisioning:
                    test_setup(portal, web, air, wait_for, args.access, args.mac_acl)
                else:
                    wait_for('QEMU_SELFTEST ipp ready', 120)
                if args.mac_acl:
                    test_mac_acl(raw, air, web, wait_for)
                elif args.access != 'off':
                    test_access(raw, air, web, wait_for, args.access)
                else:
                    test(raw, air, web, wait_for, args.check_timeout, expected_prn, model, language)
                    if args.provisioning:
                        test_printer_queues(web, air, wait_for)
                        test_lan_settings(web, air, wait_for)
                if args.hp_slot:
                    test_printer_fw_slot(web)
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
