"""Host-only IPP diagnostic regression; never contacts a physical printer."""
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import time
from http.client import HTTPConnection

ROOT = Path(__file__).resolve().parent.parent


def field(tag, name, value):
    return bytes([tag]) + struct.pack('!H', len(name)) + name + struct.pack('!H', len(value)) + value


def document():
    width, height = 600, 120
    header = bytearray(32)
    header[0] = 8
    header[1] = 0
    for offset, value in ((12, width), (16, height), (20, 150)):
        struct.pack_into('!I', header, offset, value)
    row = bytes([0]) + bytes([127, 30]) * 4 + bytes([87, 30])
    return b'UNIRAST\0' + struct.pack('!I', 1) + header + row * height


def request(doc):
    return (b'\x01\x01\x00\x02' + struct.pack('!I', 42) + b'\x01' +
            field(0x47, b'attributes-charset', b'utf-8') +
            field(0x48, b'attributes-natural-language', b'en') +
            field(0x45, b'printer-uri', b'ipp://127.0.0.1/ipp/print') +
            field(0x49, b'document-format', b'image/urf') +
            b'\x03' + doc)


def state(port):
    conn = HTTPConnection('127.0.0.1', port, timeout=5)
    try:
        conn.request('GET', '/api/state')
        r = conn.getresponse()
        assert r.status == 200
        return json.load(r)
    finally:
        conn.close()


def main():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        port = s.getsockname()[1]
    env = os.environ | {'PRINTER_DRIVER': 'generic-pclxl'}
    log = open(ROOT / 'host/out/print-diagnostics.log', 'wb')
    proc = subprocess.Popen([str(ROOT / 'host/airprint_host'), str(port)], cwd=ROOT / 'host',
                            env=env, stdout=log, stderr=log)
    try:
        for _ in range(100):
            try:
                state(port)
                break
            except (OSError, ConnectionError):
                time.sleep(.05)
        else:
            raise AssertionError('host server did not start')
        payload = request(document())
        conn = HTTPConnection('127.0.0.1', port, timeout=20)
        try:
            conn.request('POST', '/ipp/print', payload, {'Content-Type': 'application/ipp'})
            response = conn.getresponse()
            assert response.status == 200
            assert response.read()[2:4] == b'\x00\x00'
        finally:
            conn.close()
        good = state(port)['printer']['jobs'][0]
        assert good['state'] == 'completed' and good['pages'] == 1, good
        assert good['diagnostic']['result'] == 'complete' and good['diagnostic']['raster_result'] == 1, good
        assert good['diagnostic']['lines'] == good['diagnostic']['height'] == 120, good
        assert not good['diagnostic']['input_failed'] and not good['diagnostic']['write_failed'], good

        with socket.create_connection(('127.0.0.1', port), timeout=10) as sock:
            prefix = payload[:len(payload) // 2]
            head = (f'POST /ipp/print HTTP/1.1\r\nHost: 127.0.0.1\r\n'
                    f'Content-Type: application/ipp\r\nContent-Length: {len(payload)}\r\n'
                    'Connection: close\r\n\r\n').encode()
            sock.sendall(head + prefix)
            sock.shutdown(socket.SHUT_WR)
            while sock.recv(4096):
                pass
        for _ in range(100):
            bad = state(port)['printer']['jobs'][0]
            if bad['id'] != good['id'] and bad['state'] == 'aborted':
                break
            time.sleep(.05)
        else:
            raise AssertionError(f'truncated job did not abort: {bad}')
        diag = bad['diagnostic']
        assert diag['result'] == 'read-error' and diag['raster_result'] == -1, bad
        assert diag['socket_errno'] == 0, bad
        assert diag['lines'] < diag['height'] == 120, bad
        assert diag['body_remaining'] > 0 and diag['input_failed'], bad
        assert not diag['write_failed'], bad
        assert diag['bytes_out'] > 0, bad
        print('PASS print diagnostics: complete page vs truncated input')
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        log.close()

    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        fail_port = s.getsockname()[1]
    fail_env = env | {'AIRPRINT_HOST_FAIL_AFTER_BYTES': '8192'}
    proc = subprocess.Popen([str(ROOT / 'host/airprint_host'), str(fail_port)], cwd=ROOT / 'host',
                            env=fail_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                state(fail_port)
                break
            except (OSError, ConnectionError):
                time.sleep(.05)
        else:
            raise AssertionError('failing host server did not start')
        conn = HTTPConnection('127.0.0.1', fail_port, timeout=20)
        try:
            conn.request('POST', '/ipp/print', request(document()), {'Content-Type': 'application/ipp'})
            reply = conn.getresponse()
            assert reply.status == 200
            reply.read()
        finally:
            conn.close()
        failed = state(fail_port)['printer']['jobs'][0]
        assert failed['state'] == 'aborted', failed
        assert failed['diagnostic']['result'] == 'printer-write-error', failed
        assert failed['diagnostic']['bytes_out'] > 0, failed
        assert failed['diagnostic']['write_failed'] and not failed['diagnostic']['input_failed'], failed
        print('PASS print diagnostics: backend write failure differs from input truncation')
    finally:
        proc.terminate()
        proc.wait(timeout=5)


def test_callback_failures():
    # Positive raster callback stop codes are not decoded page counts.
    for stage in ('job_begin', 'page_begin', 'page_line', 'page_end'):
        with socket.socket() as sock:
            sock.bind(('127.0.0.1', 0))
            port = sock.getsockname()[1]
        env = os.environ | {'PRINTER_DRIVER': 'generic-pclxl',
                            'AIRPRINT_HOST_FAIL_CALLBACK': stage}
        proc = subprocess.Popen([str(ROOT / 'host/airprint_host'), str(port)],
                                cwd=ROOT / 'host', env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            for _ in range(100):
                try:
                    state(port)
                    break
                except (OSError, ConnectionError):
                    time.sleep(.05)
            else:
                raise AssertionError('callback-failure server did not start')
            conn = HTTPConnection('127.0.0.1', port, timeout=20)
            try:
                conn.request('POST', '/ipp/print', request(document()),
                             {'Content-Type': 'application/ipp'})
                reply = conn.getresponse()
                assert reply.status == 200
                ipp = reply.read()
            finally:
                conn.close()
            job = state(port)['printer']['jobs'][0]
            assert job['state'] == 'aborted', (stage, job)
            assert ipp[2:4] != b'\x00\x00', (stage, ipp[:8])
            assert job['pages'] == 0, (stage, job)
            assert job['diagnostic']['result'] == 'driver-error', (stage, job)
            assert not job['diagnostic']['write_failed'], (stage, job)
            print(f'PASS print diagnostics: {stage} failure aborts, never completes')
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()


def test_firmware_timeout():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
    proc = subprocess.Popen([str(ROOT / 'host/airprint_host'), str(port)],
                            cwd=ROOT / 'host', env=os.environ | {'AIRPRINT_HOST_FW_TIMEOUT': '1'},
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                state(port)
                break
            except OSError:
                time.sleep(.05)
        else:
            raise AssertionError('firmware-timeout host server did not start')
        conn = HTTPConnection('127.0.0.1', port, timeout=5)
        try:
            conn.request('POST', '/ipp/print', request(document()), {'Content-Type': 'application/ipp'})
            reply = conn.getresponse()
            assert reply.status == 200
            ipp = reply.read()
        finally:
            conn.close()
        assert ipp[2:4] == b'\x05\x07' and b'Printer firmware initialization timed out' in ipp, ipp
        job = state(port)['printer']['jobs'][0]
        assert job['state'] == 'aborted' and job['pages'] == 0, job
        assert job['diagnostic']['result'] == 'firmware-init-timeout' and job['diagnostic']['bytes_out'] == 0, job
        print('PASS print diagnostics: firmware admission timeout returns a specific IPP error and writes zero bytes')
    finally:
        proc.terminate()
        proc.wait(timeout=5)


if __name__ == '__main__':
    main()
    test_callback_failures()
    test_firmware_timeout()
