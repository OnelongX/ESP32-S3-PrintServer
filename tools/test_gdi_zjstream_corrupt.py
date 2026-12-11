"""Corrupt raw ZjStream inputs must be rejected cleanly, never hang or crash.

The offline harness validates structurally correct captures; this file feeds
damaged bytes and requires a GdiError (a diagnosable rejection) rather than an
unhandled exception, a timeout or a silent accept.
"""
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import gdi_zjstream_harness as gdi

MAGIC = b"JZJZ"


def records(data: bytes):
    """(offset, size, kind) for every record after the first magic."""
    pos = data.index(MAGIC) + 4
    out = []
    while pos + 16 <= len(data):
        size, kind, _items, _reserved, _sig = struct.unpack_from(">IIIHH", data, pos)
        out.append((pos, size, kind))
        if size < 16:
            break
        pos += size
    return out


def patch_size(data: bytes, offset: int, size: int) -> bytes:
    out = bytearray(data)
    struct.pack_into(">I", out, offset, size)
    return bytes(out)


def patch_sig(data: bytes, offset: int, sig: int) -> bytes:
    out = bytearray(data)
    struct.pack_into(">H", out, offset + 14, sig)
    return bytes(out)


def patch_kind(data: bytes, offset: int, kind: int) -> bytes:
    out = bytearray(data)
    struct.pack_into(">I", out, offset + 4, kind)
    return bytes(out)


class CorruptCaptureTests(unittest.TestCase):
    def setUp(self):
        self.valid = gdi.synthetic_capture()
        self.recs = records(self.valid)
        self.assertGreater(len(self.recs), 3)

    def rejected(self, data: bytes):
        with self.assertRaises(gdi.GdiError):
            report, _ = gdi.inspect_capture(data)
            gdi.validate(data, report)

    def test_valid_capture_passes(self):
        report, pages = gdi.inspect_capture(self.valid)
        self.assertEqual(report["magic"], "JZJZ")
        self.assertEqual(len(pages), 1)
        gdi.validate(self.valid, report)

    def test_missing_magic(self):
        self.rejected(self.valid.replace(MAGIC, b"XXXX", 1))

    def test_truncated_before_end(self):
        self.rejected(self.valid[: len(self.valid) // 2])

    def test_record_size_too_small(self):
        self.rejected(patch_size(self.valid, self.recs[0][0], 8))

    def test_record_size_beyond_input(self):
        self.rejected(patch_size(self.valid, self.recs[0][0], 0xFFFFFFFF))

    def test_record_signature_bad(self):
        self.rejected(patch_sig(self.valid, self.recs[0][0], 0x0000))

    def test_jbig_record_truncated(self):
        jbig = next(off for off, _size, kind in self.recs if kind == 4)
        size = next(size for off, size, kind in self.recs if off == jbig)
        self.rejected(patch_size(self.valid, jbig, size - 4))

    def test_unknown_record_kind(self):
        self.rejected(patch_kind(self.valid, self.recs[-2][0], 99))

    def test_missing_eoj(self):
        self.rejected(self.valid.replace(b"@PJL EOJ", b"@PJL XXX", 1))

    def test_missing_end_doc(self):
        end_doc = next(off for off, _size, kind in self.recs if kind == 1)
        self.rejected(self.valid[: end_doc])


if __name__ == "__main__":
    unittest.main(verbosity=2)
