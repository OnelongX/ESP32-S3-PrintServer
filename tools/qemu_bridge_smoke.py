"""End-to-end QEMU smoke test for RAW, IPP, and web/eSCL scanning."""

import argparse
from http.client import HTTPConnection
from pathlib import Path
import json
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


def http(port, method, path, body=None, ctype='application/xml', host=None):
    conn = HTTPConnection('127.0.0.1', port, timeout=35)
    try:
        headers = {'Content-Type': ctype, 'Connection': 'close'}
        if host is not None:
            headers['Host'] = host
        conn.request(method, path, body, headers)
        r = conn.getresponse()
        return r.status, dict(r.getheaders()), r.read()
    finally:
        conn.close()


def ipp(port, op, doc=None):
    def field(tag, name, data):
        return bytes([tag]) + struct.pack('!H', len(name)) + name + struct.pack('!H', len(data)) + data
    fields = [field(0x47, b'attributes-charset', b'utf-8'),
              field(0x48, b'attributes-natural-language', b'en'),
              field(0x45, b'printer-uri', b'ipp://localhost/ipp/print')]
    if doc is not None:
        fields.append(field(0x49, b'document-format', b'image/urf'))
    body = struct.pack('!BBHI', 1, 1, op, 42) + b'\x01' + b''.join(fields) + b'\x03' + (doc or b'')
    status, _, reply = http(port, 'POST', '/ipp/print', body, 'application/ipp')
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

    # One synthetic A4 page with a white run repeated up to 256 times per group.
    repeats = [256] * (3508 // 256) + [3508 % 256]
    depth = 24 if model is not None and expected_prn is None else 8
    doc = b'UNIRAST\0' + struct.pack('!I', 1) + bytes([depth]) + bytes(11)
    doc += struct.pack('!III', 2480, 3508, 300) + bytes(8)
    doc += b''.join(bytes([n - 1, 128]) for n in repeats)

    # A TCP probe must not open an actual USB job.
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    payload = bytes(range(256)) * 171 + b'\x00\xff\x15'
    with socket.create_connection(('127.0.0.1', raw), timeout=10) as client:
        client.sendall(payload[:4099])
        wait_for('QEMU_RAW begin', 10)
        if expected_prn is None:
            status, _, body = http(web, 'GET', path)
        else:
            status, _, body = http(web, 'POST', '/scan/last?paper=card&dpi=150')
        assert status == 503 and b'busy' in body, (status, body)
        status, _ = ipp(air, 2, doc)
        assert status == 0x0507, f'expected IPP busy, got {status:#06x}'
        client.sendall(payload[4099:])
        client.shutdown(socket.SHUT_WR)
        assert client.recv(1) == b''
    log = wait_for(f'QEMU_RAW bytes={len(payload)} crc32={zlib.crc32(payload):08x} abort=0', 10)
    assert log.count('QEMU_RAW begin') == 1, 'empty probe must not acquire the backend'
    print('PASS RAW 9100: empty probe, binary transfer and USB job exclusion')

    status, attrs = ipp(air, 2, doc)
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


def test_setup(web, wait_for):
    ap = '192.168.4.1'
    log = wait_for('QEMU_SETUP ready', 120)
    assert 'QEMU_SELFTEST ipp ready' not in log
    assert 'QEMU_SETUP one-shot request consumed' in log
    wrong_host, _, denied = http(web, 'GET', '/', host='not-the-ap.example')
    assert wrong_host == 403 and '请直接打开' in denied.decode('utf-8')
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
    assert b'lang=zh-CN' in page and '附近网络' in page.decode('utf-8')
    values = re.findall(rb'type=radio name=ssid required value="([^"]+)">', page)
    assert values == [b'QEMU &amp; WiFi', b'Cafe &lt;Guest&gt;', b'Studio &quot;2F&quot;'], values
    assert b'Cafe <Guest>' not in page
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

    def submit(password, csrf=token, media=ctype):
        from html import unescape
        body = urlencode({'ssid': unescape(values[0].decode()), 'password': password, 'token': csrf})
        return http(web, 'POST', '/configure', body, media, ap)

    bad_type, _, hint = submit('test+pass', media='text/plain')
    assert bad_type == 415 and '表单格式不正确' in hint.decode('utf-8')
    assert submit('test+pass', csrf='00' * 16)[0] == 400
    assert http(web, 'POST', '/configure', 'a' * 513, ctype, ap)[0] == 413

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
    assert submit('test+pass')[0] == 303
    wait_page(b'10.0.2.15')
    wait_for('QEMU_SETUP saved and read from NVS', 5)
    wait_for('QEMU_SELFTEST ipp ready', 15)
    status, _, page = http(web, 'GET', '/', host=ap)
    assert status == 200 and b'name=token' not in page, status
    assert http(web, 'GET', '/manage', host=ap)[0] == 404
    assert http(web, 'POST', '/rescan', urlencode({'token': token}), ctype, ap)[0] == 404
    print('PASS Wi-Fi setup portal: local Host, CSRF, invalid input, retry, success and print server handoff')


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
    parser.add_argument('--check-timeout', action='store_true', help='also exercise the 30-second RAW idle timeout')
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument('--expected-brother-prn', type=Path, help='host brother-blank-300.prn; tests the 7360 profile')
    profile.add_argument('--expected-7470d-prn', type=Path, help='host brother-7470d-blank-300.prn; tests the 7470D profile')
    profile.add_argument('--provisioning', action='store_true', help='exercise the setup portal on emulated Ethernet')
    parser.add_argument('--ota', type=Path, metavar='HARDWARE_APP',
                        help='test web OTA using this real-board app only as a wrong-profile fixture')
    parser.add_argument('--ota-rollback', action='store_true', help='test an early reboot instead of confirming an OTA')
    args = parser.parse_args()
    if args.ota_rollback and not args.ota:
        parser.error('--ota-rollback requires --ota HARDWARE_APP')
    if args.ota and args.provisioning:
        parser.error('--ota requires the non-provisioning QEMU image')
    expected_prn = args.expected_7470d_prn or args.expected_brother_prn
    model, language = ((b'Brother MFC-7470D', 'PostScript') if args.expected_7470d_prn
                       else (b'Brother MFC-7360 series', 'HBP') if args.expected_brother_prn
                       else (b'Canon MG2500', None) if args.provisioning else (None, None))
    build = args.build.resolve(strict=True)
    raw, air, web, debug = ports(4)
    with tempfile.TemporaryDirectory(prefix='esp32-print-smoke-') as tmp:
        dest = Path(tmp)
        flash = dest / 'flash.bin'
        log = dest / 'serial.log'
        subprocess.run([sys.executable, '-m', 'esptool', '--chip', 'esp32s3', 'merge-bin',
                        '--pad-to-size', '16MB', '-o', str(flash), '@flash_args'], cwd=build, check=True)
        guest = '192.168.4.1' if args.provisioning else ''
        net = ',net=192.168.4.0/24,dhcpstart=192.168.4.1' if args.provisioning else ''
        nic = f'user,model=open_eth{net},hostfwd=tcp:127.0.0.1:{raw}-{guest}:9100,'
        nic += f'hostfwd=tcp:127.0.0.1:{air}-{guest}:631,hostfwd=tcp:127.0.0.1:{web}-{guest}:80'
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
                    test_setup(web, wait_for)
                else:
                    wait_for('QEMU_SELFTEST ipp ready', 120)
                test(raw, air, web, wait_for, args.check_timeout, expected_prn, model, language)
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
