"""Generate the adapter P-256 key and refresh the firmware trust anchor.

Run it once (or when rotating the key):

    python tools/gen_adapter_key.py --key ~/.oneprint/adapter.pem

Keep the PEM offline: it signs printer catalogs (`OPC1`) and driver profiles
(`OPP1`). The committed `src/adapter_public_key.inc` is only the public half.
"""
import argparse
from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec

ROOT = Path(__file__).resolve().parents[1]


def load_or_create(path: Path):
    if path.exists():
        return serialization.load_pem_private_key(path.read_bytes(), password=None)
    key = ec.generate_private_key(ec.SECP256R1())
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption()))
    return key


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--key', type=Path, default=Path.home() / '.oneprint' / 'adapter.pem')
    parser.add_argument('--out-inc', type=Path, default=ROOT / 'src' / 'adapter_public_key.inc')
    args = parser.parse_args()

    key = load_or_create(args.key)
    nums = key.public_key().public_numbers()
    raw = b'\x04' + nums.x.to_bytes(32, 'big') + nums.y.to_bytes(32, 'big')
    lines = ['// Public key for oneprint-v1; not an OTA key.']
    for start in range(0, len(raw), 16):
        chunk = raw[start:start + 16]
        lines.append('    ' + ', '.join(f'0x{b:02x}' for b in chunk) + ',')
    args.out_inc.write_text('\n'.join(lines) + '\n')
    print(f'key: {args.key}')
    print(f'anchor: {args.out_inc}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
