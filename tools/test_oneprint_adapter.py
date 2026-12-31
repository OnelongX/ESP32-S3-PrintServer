import base64
import importlib.util
import json
import pathlib
import tempfile
import unittest

from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives import hashes, serialization

FILE = pathlib.Path(__file__).with_name('oneprint_adapter.py')

class AdapterIssuer(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location('issuer', FILE)
        self.module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.module)
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = pathlib.Path(self.tmp.name)
        self.key = ec.generate_private_key(ec.SECP256R1())
        self.pem = self.path / 'test.pem'
        self.pem.write_bytes(self.key.private_bytes(serialization.Encoding.PEM,
            serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))

    def test_signed_no_artifact_for_exact_models(self):
        for pid in ('4117', '2b17', '1317', '3d17', '3e17', '4817', '4917', '3f17'):
            wire = self.module.issue(self.pem, pid, 7, 1770000000, 1770600000)
            envelope = json.loads(wire)
            self.assertLessEqual(len(wire),4096)
            body = base64.b64decode(envelope['payload'], validate=True)
            raw_sig = base64.b64decode(envelope['signature'], validate=True)
            self.assertEqual(len(raw_sig),64)
            sig = utils.encode_dss_signature(int.from_bytes(raw_sig[:32]),int.from_bytes(raw_sig[32:]))
            self.key.public_key().verify(sig, b'ONEPRINT-ADAPTER-V1\x00'+body, ec.ECDSA(hashes.SHA256()))
            self.assertEqual(json.loads(body), {'schema':1,'revision':7,'not_before':1770000000,
                'expires_at':1770600000,'vid':'03f0','pid':pid,'artifact':None})

    def test_private_manifest_signs_only_the_private_hash_path(self):
        import hashlib
        blob = self.path / 'synthetic.dl'
        data = b'fixture'
        blob.write_bytes(data)
        digest = hashlib.sha256(data).hexdigest()
        self.module.MODELS['2b17'] = (len(data), digest)
        with self.assertRaises(ValueError):
            self.module.issue(self.pem, '2b17', 1, 1, 2, blob, private=True)
        wire = self.module.issue(self.pem, '2b17', 1, 1, 2, blob, True, private=True)
        payload = json.loads(base64.b64decode(json.loads(wire)['payload']))
        self.assertEqual(payload['artifact']['url'], f'https://oneprint.cloud/api/v1/device/firmware/v1/{digest}.dl')

    def test_ineligible_and_unapproved_payloads_are_rejected(self):
        bad=self.path/'sihp1020.dl'; bad.write_bytes(b'not the pinned payload')
        for args in [('ffff',1,1,2), ('2b17',0,1,2), ('2b17',1,2,1),
                     ('2b17',1,1,2,bad), ('2b17',1,1,2,bad,True)]:
            with self.assertRaises(ValueError):
                self.module.issue(self.pem,*args)

if __name__ == '__main__':
    unittest.main()
