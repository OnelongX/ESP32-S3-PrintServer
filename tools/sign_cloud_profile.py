import argparse
import struct
import subprocess
from pathlib import Path
from oneprint_adapter import raw_signature

# Offline issuance: the existing adapter P-256 key must match the board anchor.
# OPP1 is distinct from both HP adapter envelopes and signed application images.
def issue(key, identity, revision, openssl, selector=1):
    raw = bytes.fromhex(identity)
    if len(raw) != 32 or not 1 <= revision <= 0xffffffff or selector not in (0, 1, 2):
        raise ValueError('invalid identity or revision')
    spki = subprocess.check_output([openssl, 'pkey', '-in', str(key), '-pubout', '-outform', 'DER'])
    anchor = Path(__file__).resolve().parents[1] / 'src' / 'adapter_public_key.inc'
    import re
    expected = bytes(int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]{2}\b', anchor.read_text()))
    if spki != bytes.fromhex('3059301306072a8648ce3d020106082a8648ce3d030107034200') + expected:
        raise ValueError('key does not match adapter trust anchor')
    payload = struct.pack('<4sII32s', b'OPP1', revision, selector, raw)
    signed = subprocess.check_output([openssl, 'dgst', '-sha256', '-sign', str(key)], input=payload)
    return (payload + raw_signature(signed)).hex()

if __name__ == '__main__':
    p = argparse.ArgumentParser(description='Sign a reviewed printer family profile (offline only).')
    p.add_argument('--key', type=Path, required=True)
    p.add_argument('--identity', required=True, help='Exact identity digest from the device report')
    p.add_argument('--revision', required=True, type=int)
    p.add_argument('--openssl', default='openssl')
    p.add_argument('--restore-local', action='store_true', help='Restore built-in matching using a higher revision')
    p.add_argument('--canon-g3010', action='store_true', help='Pin the reviewed Canon G3010 family')
    p.add_argument('--approve', action='store_true', required=True)
    a = p.parse_args()
    print(issue(a.key, a.identity, a.revision, a.openssl, 0 if a.restore_local else 2 if a.canon_g3010 else 1))
