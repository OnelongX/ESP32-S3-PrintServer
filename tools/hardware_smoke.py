"""Opt-in LAN checks for a named USB bridge. Read-only unless --scan is given."""
import argparse
from http.client import HTTPConnection, HTTPException
import json
from pathlib import Path
import re
import struct
import sys
import time
from urllib.parse import quote

from n16r8_harness import require


def heap(log):
    matches = re.findall(r'heap: internal free (\d+) largest (\d+) min (\d+), psram free (\d+)', log)
    require(matches, 'no boot heap sample')
    free, largest, low, psram = map(int, matches[-1])
    require(0 < largest <= free and low <= free and psram >= 20 * 1024, 'check internal heap and PSRAM')
    print(f'boot internal free={free} largest={largest} min={low} psram free={psram}')


def jpeg(response):
    require(response.getheader('Content-Type') == 'image/jpeg', 'expected JPEG')
    head, tail, size = b'', b'', 0
    while chunk := response.read(8192):
        head = (head + chunk)[:4096] if len(head) < 4096 else head
        tail = (tail + chunk)[-2:]
        size += len(chunk)
        require(size <= 8 * 1024 * 1024, 'unexpected scan size')
    start = head.find(b'\xff\xc0')
    require(head.startswith(b'\xff\xd8') and tail == b'\xff\xd9' and size > 1000
            and 0 <= start <= len(head) - 9, 'incomplete baseline JPEG')
    height, width = struct.unpack_from('>HH', head, start + 5)
    return size, width, height


def request(host, path, method='GET'):
    conn = HTTPConnection(host, timeout=90 if '.jpg' in path else 10)
    try:
        conn.request(method, path, body=b'' if method == 'POST' else None, headers={'Connection': 'close'})
        r = conn.getresponse()
        require(r.status == (202 if method == 'POST' else 200), f'{path.split("?")[0]} HTTP {r.status}')
        if path == '/events':
            for _ in range(5):
                if r.readline(8192).strip() == b'event: state':
                    line = r.readline(8192)
                    require(line.startswith(b'data: '), 'missing state data')
                    return json.loads(line[6:])
            raise ValueError('missing state event')
        if '.jpg' in path:
            return jpeg(r)
        body = r.read(65536)
        return body.decode().splitlines() if path == '/update/status' else json.loads(body)
    finally:
        conn.close()


def ready(state, kept=None):
    p, scan = state['printer'], state['scan']
    require(p['connected'] and p['model'] == 'Brother MFC-7470D' and p['state'] == 'idle'
            and not p['active'] and state['usbip']['state'] == 'ready', '7470D unavailable or busy')
    require(state['scan_target']['mode'] == 'usb' and scan['scanner']
            and scan['state'] not in ('scanning', 'waiting'), 'scanner unavailable or busy')
    require((not scan['last'] if kept is None else scan['last_id'] == kept and scan['last']),
            'existing scan or changed ownership')


def scans(call):
    ready(call('/api/state'))
    job = call('/scan/last?paper=a4&dpi=150', 'POST')['id']
    require(job, 'scan id missing')
    end = time.monotonic() + 100
    while time.monotonic() < end:
        time.sleep(1)
        s = call('/scan/status')
        require(s['id'] == job, 'scan owner changed')
        require(s['state'] not in ('failed', 'canceled'), f"scan {s['state']} at {s['phase']}")
        if s['state'] == 'done' and s['last_id'] == job:
            break
    else:
        raise ValueError('scan timeout, check device before retrying')
    image = call('/scan/last.jpg?id=' + quote(job, safe=''))
    require(image == (s['last'], 1240, 1754) and s['lines'] == 1754, 'unexpected kept A4')
    print('PASS kept A4 150 dpi 1240x1754')
    ready(call('/api/state'), job)
    require(call('/scan/stream.jpg?paper=card&dpi=150')[1:] == (600, 425), 'unexpected card JPEG')
    time.sleep(1)
    final = call('/api/state')
    ready(final)
    require(final['scan']['state'] == 'done', 'stream incomplete')
    print('PASS card stream 150 dpi 600x425, retained bytes zero')


def check(call, version, model, job_id=None, scan=False):
    status = call('/update/status')
    require(len(status) >= 3 and status[0] == version and status[1] in ('ota_0', 'ota_1')
            and status[2] == 'valid', 'unexpected firmware, slot or validation state')
    state = call('/api/state')
    p = state['printer']
    require(p['connected'] and p['model'] == model and state['target']['mode'] == 'usb', 'wrong USB target')
    usb = call('/api/usb-diagnostics')
    require(usb['claimed'] and usb['driver'], 'USB driver missing')
    if model == 'Brother MFC-7470D':
        require((usb['vid'], usb['pid'], usb['driver']) == (0x04f9, 0x0271, 'brother-mfc7470d'),
                'unexpected 7470D USB identity')
    require(call('/events')['printer']['model'] == model, 'SSE model mismatch')
    st = call('/scan/status')
    require(st['scanner'] == state['scan']['scanner'], 'scanner state mismatch')
    print(f"PASS {version} {status[1]} valid, {model} {usb['driver']} {p['state']}, SSE, scan={st['state']}")
    if job_id is not None:
        job = next((j for j in p['jobs'] if j['id'] == job_id), None)
        require(job, 'job no longer in recent history')
        d = job['diagnostic']
        fields = ('width', 'height', 'dpi', 'lines', 'body_remaining', 'socket_errno',
                  'bytes_out', 'driver_end_ok', 'input_failed', 'write_failed')
        print(f"Job {job_id} {job['state']} pages={job['pages']} input={job['bytes']}",
              ' '.join(f'{k}={d.get(k, "unknown")}' for k in fields))
        print('Bridge metadata only. Check the physical output separately.')
    if scan:
        require(model == 'Brother MFC-7470D', 'this scan fixture requires the 7470D')
        scans(call)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', required=True)
    parser.add_argument('--version', required=True)
    parser.add_argument('--model', required=True)
    parser.add_argument('--job', type=int)
    parser.add_argument('--boot-log', type=Path)
    parser.add_argument('--scan', action='store_true', help='operate 7470D scanner twice, consuming its new kept scan')
    args = parser.parse_args()
    try:
        if args.boot_log:
            heap(args.boot_log.read_text('utf8', errors='replace'))
        check(lambda path, method='GET': request(args.host, path, method), args.version, args.model, args.job, args.scan)
    except (ValueError, OSError, HTTPException, KeyError, TypeError) as e:
        sys.exit(f'FAIL hardware check: {e}')
