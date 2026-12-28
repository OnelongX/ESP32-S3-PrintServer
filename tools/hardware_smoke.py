"""Opt-in LAN checks for a named USB bridge. Read-only unless --scan is given."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from http.client import HTTPConnection, HTTPException
import json
from pathlib import Path
import re
import struct
import sys
import time
from urllib.parse import quote
import zlib

from n16r8_harness import ROOT, require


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


def state_event(response, allow_heartbeat=False):
    for _ in range(5):
        line = response.readline(8192)
        require(line.endswith(b'\n'), '/events closed or truncated')
        if allow_heartbeat and line.strip() == b': keep-alive':
            return None
        if line.strip() == b'event: state':
            line = response.readline(8192)
            require(line.startswith(b'data: ') and line.endswith(b'\n'), '/events missing state data')
            return json.loads(line[6:])
    raise ValueError('/events missing state event')


def request(host, path, method='GET', timeout=10):
    conn = HTTPConnection(host, timeout=90 if '.jpg' in path else timeout)
    label = path.split('?')[0]
    try:
        conn.request(method, path, body=b'' if method == 'POST' else None, headers={'Connection': 'close'})
        with conn.getresponse() as r:
            require(r.status == (202 if method == 'POST' else 200), f'{label} HTTP {r.status}')
            if path == '/events':
                return state_event(r)
            if '.jpg' in path:
                return jpeg(r)
            size = r.length
            body = r.read(65537)
            require(len(body) <= 65536, f'{label} response too large')
            require(size is None or size == len(body), f'{label} short body {len(body)}/{size}')
            return body.decode().splitlines() if path == '/update/status' else json.loads(body)
    except TimeoutError as exc:
        raise ValueError(f'{label} timeout') from exc
    finally:
        conn.close()


def asset(host, path, expected, timeout):
    start = time.monotonic()
    try:
        with closing(HTTPConnection(host, timeout=timeout)) as conn:
            conn.request('GET', path, headers={'Accept-Encoding': 'gzip', 'Connection': 'close'})
            with conn.getresponse() as r:
                require(r.status == 200, f'{path} HTTP {r.status}')
                require(r.getheader('Content-Encoding') == 'gzip', f'{path} missing gzip')
                size = r.length
                require(size is not None and 0 < size <= len(expected) + 65536, f'{path} invalid Content-Length')
                body = bytearray()
                while len(body) < size:
                    chunk = r.read1(32768)
                    require(chunk, f'{path} short body {len(body)}/{size}')
                    body.extend(chunk)
                    require(time.monotonic() - start <= timeout, f'{path} download timeout')
    except TimeoutError as exc:
        raise ValueError(f'{path} timeout after {timeout}s') from exc
    except (OSError, HTTPException) as exc:
        raise ValueError(f'{path} transfer failed: {exc}') from exc
    decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
    try:
        raw = decoder.decompress(body, len(expected) + 1)
    except zlib.error as exc:
        raise ValueError(f'{path} invalid gzip') from exc
    require(decoder.eof and not decoder.unused_data and raw == expected, f'{path} mismatch with web/dist')
    return f'{path} {size}B {round(1000 * (time.monotonic() - start))}ms'


def workbench(host, model, dist=ROOT / 'web/dist', timeout=4):
    """Hold an SSE connection while loading the same entry assets as a browser."""
    html = (dist / 'index.html').read_bytes()
    paths = sorted(set(re.findall(r'''(?:src|href)=["'](/assets/[\w.-]+\.(?:js|css))["']''',
                                  html.decode('utf8'))))
    require({Path(p).suffix for p in paths} == {'.js', '.css'}, 'missing JS or CSS in web/dist/index.html')
    files = {p: (dist / p[1:]).read_bytes() for p in paths}

    def verify(snapshot):
        printer = snapshot['printer']
        require(printer['connected'] and printer['model'] == model and isinstance(snapshot['scan'], dict),
                'workbench device state mismatch')

    health = request(host, '/api/settings/health', timeout=timeout)
    # The idle hub sends a keep-alive every 15 seconds.
    with closing(HTTPConnection(host, timeout=20)) as conn, ThreadPoolExecutor(max_workers=2) as pool:
        conn.request('GET', '/events', headers={'Accept': 'text/event-stream'})
        with conn.getresponse() as events:
            require(events.status == 200 and events.headers.get_content_type() == 'text/event-stream',
                    '/events unavailable')
            verify(state_event(events))
            for n in range(1, 4):
                asset(host, '/', html, timeout)
                downloads = [pool.submit(asset, host, p, data, timeout) for p, data in files.items()]
                results = [f.result() for f in downloads]
                verify(request(host, '/api/state', timeout=timeout))
                current = request(host, '/api/settings/health', timeout=timeout)
                require(current['uptime'] >= health['uptime'], 'uptime decreased during workbench check')
                for key in ('settingsFailures', 'otaFailures'):
                    require(current[key] == health[key], f'{key} changed during workbench check')
                health = current
                ram = health['internal']
                print(f"round {n} uptime={health['uptime']} internal={ram['free']} largest={ram['largest']} "
                      f"min={ram['minimum']} psram={health['psram']['free']}", *results)
            followup = state_event(events, allow_heartbeat=True)
            if followup is not None:
                verify(followup)
    print('PASS workbench: 3 concurrent loads, state, health and SSE')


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
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--scan', action='store_true', help='operate 7470D scanner twice, consuming its new kept scan')
    mode.add_argument('--workbench', action='store_true', help='read-only concurrent page checks against web/dist')
    args = parser.parse_args()
    try:
        if args.boot_log:
            heap(args.boot_log.read_text('utf8', errors='replace'))
        check(lambda path, method='GET': request(args.host, path, method), args.version, args.model, args.job, args.scan)
        if args.workbench:
            workbench(args.host, args.model)
    except (ValueError, OSError, HTTPException, KeyError, TypeError) as e:
        sys.exit(f'FAIL hardware check: {e}')
