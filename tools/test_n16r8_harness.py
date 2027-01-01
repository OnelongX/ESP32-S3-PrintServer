"""No board required. Run the real scan worker startup code with fake ESP calls."""
import gzip
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

import hardware_smoke as smoke

from n16r8_harness import ROOT, PARTITIONS, config, function, layout, profile, source_rules


class HardwareRules(unittest.TestCase):
    def test_sources(self):
        source_rules()

    def test_cloud_identity_survives_recovery_policy(self):
        recovery = (ROOT / 'src/recovery.c').read_text('utf8')
        identity = (ROOT / 'src/cloud_identity.h').read_text('utf8')
        cloud = (ROOT / 'src/cloud_control.c').read_text('utf8')
        clear = function(recovery, 'clear_cloud_runtime')
        reset = function(recovery, 'recovery_clear_settings')
        settings = function(cloud, 'cloud_settings')
        self.assertIn('clear_cloud_runtime();', reset)
        self.assertNotRegex(reset, r'nvs_open\(NS_CLOUD.*?nvs_erase_all\s*\(')
        self.assertNotIn('"sign_p256"', clear)
        self.assertNotIn('"sign_bound"', clear)
        self.assertIn('"opd_dev"', clear)
        self.assertIn('"drvpack"', clear)
        self.assertIn('OnePrint signing identity v1:', identity)
        self.assertIn('legacy_owner', identity)
        self.assertIn('clear_sign_bound();', settings)
        signer = identity.split('static bool open_signer', 1)[1].split('static bool registration_body', 1)[0]
        self.assertNotIn('!has_bearer(&config)', signer)

    def test_worker_and_flash_dispatch(self):
        scan = (ROOT / 'components/scanner/scan_service.c').read_text('utf8')
        esp = (ROOT / 'src/airprint_esp.c').read_text('utf8')
        stack = re.search(r'^#define THREAD_STACK .*$', scan, re.M)[0]
        with tempfile.TemporaryDirectory(prefix='oneprint-policy-') as tmp:
            path = Path(tmp)
            (path / 'policy_under_test.h').write_text('\n'.join((
                stack, function(scan, 'create_scan_worker'),
                function(esp, 'scan_last_jpg_has_id'),
                function(esp, 'http_touches_flash'))), 'utf8')
            exe = path / ('policy.exe' if os.name == 'nt' else 'policy')
            subprocess.run([os.environ.get('CC', 'gcc'), '-std=c11', '-Wall', '-Werror',
                            '-I', tmp, ROOT / 'host/scan_worker_policy.c', '-o', exe], check=True)
            subprocess.run([exe], check=True)

    def test_7470d_airprint(self):
        with tempfile.TemporaryDirectory(prefix='oneprint-7470d-') as tmp:
            exe = Path(tmp) / ('print.exe' if os.name == 'nt' else 'print')
            subprocess.run([os.environ.get('CC', 'gcc'), '-std=gnu11', '-O2', '-Wall', '-Werror',
                            '-DSTANDALONE_7470D', '-Icomponents/airprint/include',
                            'host/brother_7470d_host.c', 'components/airprint/printer_driver.c',
                            'components/printers/brother_7470d.c', '-o', exe], cwd=ROOT, check=True)
            subprocess.run([exe, tmp], check=True)
            subprocess.run([sys.executable, ROOT / 'tools/check_brother_7470d_print.py', tmp], check=True)

    @patch('sys.stdout', new_callable=io.StringIO)
    def test_board_checks(self, _output):
        model = 'Brother MFC-7470D'
        state = dict(printer=dict(model=model, connected=True, state='idle', active=0),
                     target=dict(mode='usb'), scan_target=dict(mode='usb'),
                     usbip=dict(state='ready'), scan=dict(scanner=True, state='done', last=0))
        kept = dict(scanner=True, id='a', last_id='a', lines=1754, state='done', phase='done', last=1234)
        reads = {'/update/status': ['0.5.5', 'ota_0', 'valid'], '/api/state': state, '/events': state,
                 '/api/usb-diagnostics': dict(vid=0x04f9, pid=0x0271, claimed=True, driver='brother-mfc7470d'),
                 '/scan/status': state['scan']}
        smoke.check(reads.__getitem__, '0.5.5', model)
        with self.assertRaises(ValueError):
            smoke.check(reads.__getitem__, '0.5.6', model, scan=True)
        for busy in (dict(scan=kept), dict(printer=dict(state['printer'], active=1)),
                     dict(scan_target=dict(mode='network')), dict(usbip=dict(state='attached'))):
            with self.assertRaises(ValueError):
                smoke.scans({'/api/state': dict(state, **busy)}.__getitem__)
        steps = iter([('/api/state', 'GET', state), ('/scan/last?paper=a4&dpi=150', 'POST', {'id': 'a'}),
                      ('/scan/status', 'GET', kept), ('/scan/last.jpg?id=a', 'GET', (1234, 1240, 1754)),
                      ('/api/state', 'GET', dict(state, scan=kept)),
                      ('/scan/stream.jpg?paper=card&dpi=150', 'GET', (2345, 600, 425)),
                      ('/api/state', 'GET', state)])

        def fake(path, method='GET'):
            url, verb, result = next(steps)
            self.assertEqual((path, method), (url, verb))
            return result

        with patch.object(smoke.time, 'sleep'):
            smoke.scans(fake)
        self.assertIsNone(next(steps, None))
        smoke.heap('heap: internal free 30799 largest 19456 min 10872, psram free 7772148')
        with self.assertRaises(ValueError):
            smoke.heap('heap: internal free 30799 largest 19456 min 10872, psram free 0')
        raw = b'\xff\xd8\xff\xc0\x00\x11\x08' + struct.pack('>HH', 425, 600) + bytes(9000) + b'\xff\xd9'
        for data in (raw, raw[:-1]):
            response = io.BytesIO(data)
            response.getheader = lambda k: 'image/jpeg'
            if data == raw:
                self.assertEqual(smoke.jpeg(response), (len(data), 600, 425))
            else:
                with self.assertRaises(ValueError):
                    smoke.jpeg(response)

    def test_wrong_build_profiles(self):
        normal = 'IDF_TARGET:STRING=esp32s3\nPRINTSERVER_USBIP:BOOL=OFF\n'
        profile(normal, 'normal')
        for extra in ('PRINTSERVER_USBIP:BOOL=ON', 'PRINTSERVER_USBIP_IMPORT:BOOL=ON',
                      'PRINTSERVER_QEMU_SELFTEST:UNINITIALIZED=ON', 'IDF_TARGET:STRING=esp32'):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                profile(normal + extra, 'normal')

    def test_defaults(self):
        defaults = (ROOT / 'sdkconfig.defaults').read_text('utf8')
        for key in ('SPIRAM_MODE_OCT', 'ESPTOOLPY_FLASHSIZE_16MB', 'SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY',
                    'BOOTLOADER_APP_ROLLBACK_ENABLE', 'MBEDTLS_EXTERNAL_MEM_ALLOC', 'SPIRAM_MALLOC_ALWAYSINTERNAL',
                    'SPIRAM_TRY_ALLOCATE_WIFI_LWIP'):
            with self.subTest(key=key), self.assertRaises(ValueError):
                config(defaults + f'\nCONFIG_{key}=0\n', defaults=True)

    def test_native_usb_and_psram_pins(self):
        base = (ROOT / 'sdkconfig.defaults').read_text('utf8') + '\n' + '\n'.join((
            'CONFIG_IDF_TARGET="esp32s3"', 'CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y',
            'CONFIG_STATUS_LED_GPIO=48', 'CONFIG_PRINT_BUTTON_GPIO=0',
            'CONFIG_PRINT_BUTTON2_GPIO=4', 'CONFIG_USER_BUTTON_GPIO=5',
            'CONFIG_OLED_SDA_GPIO=42', 'CONFIG_OLED_SCL_GPIO=41'))
        config(base)
        for pin in (0, 19, 20, 26, 35, 37, 41, 49):
            with self.subTest(pin=pin), self.assertRaises(ValueError):
                config(base + f'\nCONFIG_STATUS_LED_GPIO={pin}')

    def test_moved_partition(self):
        raw = bytearray(b'\xff' * 0xc00)
        for i, (name, typ, sub, offset, size) in enumerate(PARTITIONS):
            struct.pack_into('<HBBII16sI', raw, 32*i, 0x50AA, typ, sub, offset, size, name.encode(), 0)
        for name in ('ota_0', 'ota_1', 'prn_fw'):
            start = next(i for i, p in enumerate(PARTITIONS) if p[0] == name) * 32
            bad = raw.copy()
            bad[start+5] ^= 0x10
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, name):
                layout(bad)

    def test_tls_worker_stacks(self):
        real_read = Path.read_text
        for rel, pattern, bad, expected in (
            ('printer_fw_store.c', r'#define\s+PFW_SUPERVISOR_STACK\s+\(\d+\s*\*\s*1024\)',
             '#define PFW_SUPERVISOR_STACK (8 * 1024)', 'PFW_SUPERVISOR_STACK'),
            ('pb_remote_esp32.c', r'#define\s+ESP_WSS_TASK_STACK\s+\d+u?',
             '#define ESP_WSS_TASK_STACK 6144u', 'ESP_WSS_TASK_STACK'),
            ('recovery.c', r'MALLOC_CAP_INTERNAL\s*\|\s*MALLOC_CAP_8BIT',
             'MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT', 'recovery/factory-reset'),
        ):
            def fake_read(path_self, *args, _rel=rel, _pat=pattern, _bad=bad, **kwargs):
                text = real_read(path_self, *args, **kwargs)
                return re.sub(_pat, _bad, text, count=1) if path_self.name == _rel else text
            with self.subTest(file=rel), patch.object(Path, 'read_text', fake_read):
                with self.assertRaisesRegex(ValueError, expected):
                    source_rules()


class WorkbenchTests(unittest.TestCase):
    """Use loopback so preflight exercises real HTTP framing without a board."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dist = Path(tmp.name)
        (self.dist / 'assets').mkdir()
        (self.dist / 'index.html').write_bytes(
            b'<script src="/assets/test.js"></script><link rel="stylesheet" href="/assets/test.css">')
        (self.dist / 'assets/test.js').write_bytes(os.urandom(110000))
        (self.dist / 'assets/test.css').write_bytes(b'body{color:black}')
        self.fault = ''
        self.loaded = threading.Event()
        self.release = threading.Event()
        self.pair = threading.Barrier(2, timeout=2)
        self.requests = []
        self.state = json.dumps(dict(printer=dict(connected=True, model='Fixture'), scan={})).encode()
        case = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                path = self.path
                case.requests.append(path)
                self.send_response(200)
                if path == '/events':
                    self.send_header('Content-Type', 'text/event-stream')
                    self.end_headers()
                    self.wfile.write(b'retry: 2000\n\nevent: state\ndata: ' + case.state + b'\n\n')
                    if case.fault != 'drop' and case.loaded.wait(4):
                        self.wfile.write(b': keep-alive\n\n')
                    return
                if path == '/api/settings/health':
                    uptime = 1 if case.fault == 'reset' and case.loaded.is_set() else 100
                    failures = int(case.fault == 'worker' and case.loaded.is_set())
                    data = json.dumps(dict(uptime=uptime, internal=dict(free=20000, largest=12000, minimum=2500),
                                           psram=dict(free=7000000), settingsFailures=failures, otaFailures=0)).encode()
                elif path == '/api/state':
                    case.loaded.set()
                    data = case.state
                else:
                    if path.startswith('/assets/'):
                        case.pair.wait()  # Both downloads must actually overlap.
                    raw = (case.dist / ('index.html' if path == '/' else path[1:])).read_bytes()
                    if path.endswith('.css') and case.fault == 'wrong':
                        raw = b'body{color:white}'
                    data = gzip.compress(raw)
                    self.send_header('Content-Encoding', 'gzip')
                extra = int(path == '/api/state' and case.fault == 'partial-state')
                self.send_header('Content-Length', str(len(data) + extra))
                self.end_headers()
                if path.endswith('.js') and case.fault == 'stall':
                    case.release.wait(4)  # 200 and headers only, no body.
                    return
                self.wfile.write(data[:-1] if path.endswith('.js') and case.fault == 'short' else data)

        server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.host = f'127.0.0.1:{server.server_port}'
        thread = threading.Thread(target=server.serve_forever, args=(0.02,))
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        self.addCleanup(self.loaded.set)
        self.addCleanup(self.release.set)

    def run_check(self):
        with patch('sys.stdout', new_callable=io.StringIO):
            smoke.workbench(self.host, 'Fixture', self.dist, timeout=0.7)

    def test_concurrent_assets_and_live_events(self):
        self.run_check()
        for path in ('/', '/assets/test.js', '/assets/test.css', '/api/state'):
            self.assertEqual(self.requests.count(path), 3)
        self.assertEqual(self.requests.count('/events'), 1)

    def test_failures(self):
        for fault, message in [('stall', 'test.js.*timeout'), ('short', 'test.js.*short'),
                               ('wrong', 'test.css.*mismatch'), ('drop', 'events'), ('reset', 'uptime'),
                               ('worker', 'settingsFailures'), ('partial-state', '/api/state.*short')]:
            with self.subTest(fault=fault), self.assertRaisesRegex(ValueError, message):
                self.fault = fault
                self.loaded.clear()
                self.run_check()


if __name__ == '__main__':
    unittest.main()
