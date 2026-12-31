"""Issue static OnePrint adapter manifests. Use an offline P-256 key, not the OTA key."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import subprocess
import time

MODELS = {
    '4117': (129143, '5aeaca1afb6c9e0baa8f20b70b8b5c49701b6b5a97f1014ad750227d71548cf6'),
    '2b17': (128999, '9a6d03c858d9cf64ba86fdbe6cf0beec1297d2e45e606162b19f3857efae4ff4'),
    '1317': (116925, 'b05161586aca021289755730cf73751b642a643cfd7fdc80ab4bf23cb49b42d2'),
    '3d17': (222443, 'f96eae07b6f7ea8bf94cb078707a6f23909bc5dea11df3cc5a1429ed8843652b'),
    '3e17': (222571, 'dcb23baee83d463f7f8fa8d3235302280535ee7c673d4f21cdbe2146d446ec33'),
    '4817': (222443, 'f96eae07b6f7ea8bf94cb078707a6f23909bc5dea11df3cc5a1429ed8843652b'),
    '4917': (222571, 'dcb23baee83d463f7f8fa8d3235302280535ee7c673d4f21cdbe2146d446ec33'),
    '3f17': (248683, 'b840db4380d19544eceb21434ac8c2c2339cb799e6bdc55f01696a5f1c895166'),
}
ORIGIN = 'https://oneprint.cloud'
KEY_ID = 'oneprint-v1'
DOMAIN = b'ONEPRINT-ADAPTER-V1\x00'


def raw_signature(der):
    if len(der) < 8 or der[0] != 0x30 or der[1] != len(der)-2:
        raise ValueError('invalid P-256 DER signature')
    pos, raw = 2, b''
    for _ in range(2):
        if pos+2 > len(der) or der[pos] != 2:
            raise ValueError('invalid DER integer')
        n = der[pos+1]
        pos += 2
        if not 1 <= n <= 33 or pos+n > len(der) or der[pos] & 128:
            raise ValueError('invalid DER integer value')
        raw += int.from_bytes(der[pos:pos+n], 'big').to_bytes(32, 'big')
        pos += n
    if pos != len(der):
        raise ValueError('trailing DER data')
    return raw


def issue(key, pid, revision, start, end, file=None, approved=False, openssl='openssl', *, private=False):
    if pid not in MODELS or not (0 < revision <= 4294967295 and 0 < start < end <= 4102444800):
        raise ValueError('invalid model, revision or validity window')
    if private and file is None:
        raise ValueError('private manifest requires an approved artifact')
    artifact = None
    if file is not None:
        if not approved:
            raise ValueError('artifact needs explicit distribution approval')
        length, digest = MODELS[pid]
        with Path(file).open('rb') as f:
            data = f.read(length+1)
        if len(data) != length or hashlib.sha256(data).hexdigest() != digest:
            raise ValueError('artifact does not match the exact model pin')
        scope = '/api/v1/device' if private else ''
        artifact = {'url': f'{ORIGIN}{scope}/firmware/v1/{digest}.dl', 'size': length, 'sha256': digest}
    dump = lambda obj: json.dumps(obj, separators=(',', ':')).encode('ascii')
    data = dump(dict(schema=1, revision=revision, not_before=start, expires_at=end,
                     vid='03f0', pid=pid, artifact=artifact))
    # Check the key algorithm/curve as well as bounding its output.
    spki = subprocess.check_output([openssl, 'pkey', '-in', str(key), '-pubout', '-outform', 'DER'])
    if len(spki) != 91 or not spki.startswith(bytes.fromhex('3059301306072a8648ce3d020106082a8648ce3d03010703420004')):
        raise ValueError('adapter signing key must be P-256')
    der = subprocess.check_output([openssl, 'dgst', '-sha256', '-sign', str(key)], input=DOMAIN+data)
    b64 = lambda b: base64.b64encode(b).decode('ascii')
    return dump(dict(key_id=KEY_ID, payload=b64(data), signature=b64(raw_signature(der))))+b'\n'


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--key', type=Path, required=True)
    p.add_argument('--pid', choices=MODELS, required=True)
    p.add_argument('--revision', type=int, required=True)
    p.add_argument('--not-before', type=int, default=int(time.time())-300)
    p.add_argument('--expires-at', type=int, required=True)
    p.add_argument('--artifact', type=Path)
    p.add_argument('--distribution-approved', action='store_true')
    p.add_argument('--private', action='store_true', help='scope the artifact to device-authorized downloads')
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--openssl', default='openssl')
    a = p.parse_args()
    wire = issue(a.key, a.pid, a.revision, a.not_before, a.expires_at, a.artifact,
                 a.distribution_approved, a.openssl, private=a.private)
    # Don't overwrite a previously issued version by accident.
    with a.output.open('xb') as f:
        f.write(wire)


if __name__ == '__main__':
    main()
