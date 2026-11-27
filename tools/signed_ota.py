"""Upload one signed ESPPrint package to a trusted LAN device. Never retry a POST."""
import argparse
import hashlib
from http.client import HTTPConnection, HTTPException
import os
from pathlib import Path
import re
import time


def status(host):
    c = HTTPConnection(host, timeout=4)
    try:
        c.request('GET', '/update/status')
        r = c.getresponse()
        lines = r.read(256).decode('ascii').splitlines()
        if r.status != 200 or len(lines) != 4 or lines[1] not in ('ota_0', 'ota_1'):
            raise ValueError('unexpected update/status response')
        return lines
    finally:
        c.close()


def number(v):
    m = re.fullmatch(r'(\d+)\.(\d+)\.(\d+)(?:-[\w.-]+)?', v)
    if not m:
        raise ValueError(f'invalid firmware version: {v!r}')
    return tuple(map(int,m.groups()))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('host', help='board address, optionally with port')
    ap.add_argument('package', type=Path)
    ap.add_argument('--token', default=os.environ.get('ESPPRINT_TOKEN', ''), help='optional LAN_TOKEN value')
    args = ap.parse_args()
    if not 140+4096 <= args.package.stat().st_size <= 140+4*1024*1024:
        raise SystemExit('invalid package size')
    data = args.package.read_bytes()
    if (data[:8] != b'ESPSIGN1' or int.from_bytes(data[40:44],'little') != len(data)-140 or
        data[8:40] != data[140+48:140+80] or data[44:76] != data[-32:] or
        hashlib.sha256(memoryview(data)[140:-32]).digest() != data[-32:]):
        raise SystemExit('invalid or damaged package')
    target = data[8:40].split(b'\0')[0].decode('ascii')
    before,slot,verify,guard = status(args.host)
    if verify != 'valid' or guard == 'uploading' or number(target) <= number(before):
        raise SystemExit(f'not uploading: {before} {slot} {verify} {guard}, target {target}')
    print(f'{before} ({slot}) -> {target}: uploading once',flush=True)
    headers={'Content-Type':'application/octet-stream','Connection':'close'}
    if args.token:
        headers['X-Print-Token']=args.token
    c = HTTPConnection(args.host, timeout=110)
    try:
        c.request('POST','/update/signed',data,headers)
        r=c.getresponse()
        msg=r.read(1024).decode('utf8',errors='replace')
        if r.status != 202:
            raise SystemExit(f'HTTP {r.status}: {msg}')
        print('HTTP 202: waiting for boot and health confirmation',flush=True)
    except (OSError,HTTPException):
        print('Upload response lost; checking status without retransmitting',flush=True)
    finally:
        c.close()
    end=time.monotonic()+210
    while time.monotonic()<end:
        try:
            ver,current,verify,_=status(args.host)
            if ver==target and current!=slot and verify=='valid':
                print(f'confirmed: {ver} {current} valid');return
        except (OSError,HTTPException,ValueError):
            pass
        time.sleep(2)
    raise SystemExit('update not confirmed; inspect GET /update/status; not retried')


if __name__=='__main__':
    main()
