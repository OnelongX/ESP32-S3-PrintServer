"""Sign only a built application. Never distribute a signing key."""
import sys, hashlib, struct, re
from pathlib import Path
from cryptography.hazmat.primitives import serialization, hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

def package(data,key,pub):
    if len(data)<1024 or len(data)>0x3f0000 or data[0]!=0xE9 or data[12:14]!=b'\x09\x00':
        raise ValueError('Expected an ESP32-S3 application image')
    if data[80:112].split(b'\0')[0]!=b'OnePrintHP':
        raise ValueError('Unexpected project')
    version = data[48:80]
    if not re.fullmatch(rb'[0-9]+\.[0-9]+\.[0-9]+', version.split(b'\0')[0]):
        raise ValueError('Expected a numeric firmware version')
    if data[23] != 1 or hashlib.sha256(data[:-32]).digest() != data[-32:]:
        raise ValueError('Expected an ESP image with a valid appended SHA-256')
    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(key.curve, ec.SECP256R1):
        raise ValueError('Expected P-256')
    header = struct.pack('<8s32sI32s', b'ESPSIGN1', version, len(data), data[-32:])
    sig = key.sign(header, ec.ECDSA(hashes.SHA256()))
    pub.verify(sig, header, ec.ECDSA(hashes.SHA256()))
    r, s = decode_dss_signature(sig)
    return header + r.to_bytes(32,'big') + s.to_bytes(32,'big') + data

if __name__=='__main__':
    if len(sys.argv)!=4: raise SystemExit('python sign.py PRIVATE_KEY APP.bin RELEASE.espota')
    key=serialization.load_pem_private_key(Path(sys.argv[1]).read_bytes(),password=None)
    inc = (Path(__file__).parent/'main/ota_public_key.inc').read_text(encoding='utf-8')
    raw = bytes(int(b,16) for b in re.findall(r'0x([0-9a-fA-F]{2})',inc))
    pub = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(),raw)
    Path(sys.argv[3]).write_bytes(package(Path(sys.argv[2]).read_bytes(),key,pub))
