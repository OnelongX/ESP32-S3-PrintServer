"""Listen for one USB hotplug diagnosis; never send UART bytes or request a reset.
Only allowlisted USB metadata is printed (no serial numbers, jobs, or document data).
Usage: python -u tools/watch_usb_attach.py COM6 --seconds 600
"""
import argparse
import re
import time

import serial

ANSI = re.compile(r'\x1b\[[0-9;]*m')
PATTERNS = [
    r'new USB device at address \d+', r'cannot open USB device \d+: [A-Z_0-9]+',
    r'interface \d+ alt \d+: class [0-9a-f/]+', r'endpoint 0x[0-9a-f]+ [^,]{1,12}, max packet \d+',
    r'not a printer \(no printer-class interface with a bulk OUT endpoint\), ignoring',
    r'printer interface \d+ alt \d+, bulk OUT 0x[0-9a-f]+, bulk IN 0x[0-9a-f]+',
    r'scanner interface \d+, bulk OUT 0x[0-9a-f]+, bulk IN 0x[0-9a-f]+ \(max packet \d+\)',
    r'cannot claim scanner interface \d+: [A-Z_0-9]+', r'no scanner interface',
    r'printer disconnected', r'printer resources released', r'USB host started, waiting for a printer',
    r'printer [0-9a-f]{4}:[0-9a-f]{4}: driver [a-z0-9-]+',
]

def extract(line):
    m = re.search(r': ([a-f\d]{4}:[a-f\d]{4}) "', line, re.I)
    if m:
        return 'USB VID:PID ' + m[1]
    m = re.search(r'printer ([a-f\d]{4}:[a-f\d]{4}).*has no AirPrint or scanner driver', line, re.I)
    if m:
        return 'RAW-only; no matched driver for ' + m[1]
    for pattern in PATTERNS:
        m = re.search(pattern, line, re.I)
        if m:
            return m[0]
    return None

if __name__ == '__main__':
    ap = argparse.ArgumentParser(); ap.add_argument('port'); ap.add_argument('--seconds', type=int, default=600); args = ap.parse_args()
    with serial.Serial(port=None, baudrate=115200, timeout=0.3) as uart:
        uart.dtr = uart.rts = False
        uart.port = args.port
        uart.open()
        deadline = time.monotonic() + args.seconds
        def log(msg):
            print(time.strftime('%H:%M:%S'), msg, flush=True)
        log(f'READY {args.port} until ' + time.strftime('%H:%M:%S', time.localtime(time.time()+args.seconds)))
        buf = b''; count = 0
        while time.monotonic() < deadline:
            chunk = uart.read(uart.in_waiting or 1)
            if not chunk: continue
            *lines, buf = (buf+chunk).split(b'\n');buf=buf[-4096:]
            for line in lines:
                msg = extract(ANSI.sub('',line.decode('utf8','replace')))
                if msg:
                    count += 1; log(msg)
        log(f'END events={count}')