"""Offline tests for the HP GDI/ZjStream review harness (no decoder needed)."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gdi_zjstream_harness as gdi


class GdiHarnessTests(unittest.TestCase):
    def test_synthetic_a4_valid(self):
        data = gdi.synthetic_capture()
        report, pages = gdi.inspect_capture(data)
        self.assertEqual(len(pages), 1)
        summary = gdi.validate(data, report)
        self.assertEqual(summary["pages"][0]["paper"], "A4")
        self.assertEqual(summary["pages"][0]["raster"], [4992, 7016])
        self.assertIn(b"@PJL JOB", data[:report["prefix_bytes"]])

    def test_synthetic_letter_valid(self):
        data = gdi.synthetic_capture(paper=1)
        report, _ = gdi.inspect_capture(data)
        summary = gdi.validate(data, report)
        self.assertEqual(summary["pages"][0]["paper"], "Letter")
        self.assertEqual(summary["pages"][0]["raster"], [5120, 6600])

    def test_wrong_dpi_rejected(self):
        data = gdi.synthetic_capture(dpi=300)
        report, _ = gdi.inspect_capture(data)
        with self.assertRaises(gdi.GdiError):
            gdi.validate(data, report)

    def test_wrong_paper_rejected(self):
        data = gdi.synthetic_capture(paper=9)
        report, _ = gdi.inspect_capture(data)
        report["pages"][0]["fields"]["paper"] = 99
        with self.assertRaises(gdi.GdiError):
            gdi.validate(data, report)

    def test_pbm_parse(self):
        pbm = b"P4\n10 2\n" + b"\x00\x00\x00\x00"
        self.assertEqual(gdi._decode_pbm(pbm), (10, 2, b"\x00\x00\x00\x00"))
        with self.assertRaises(gdi.GdiError):
            gdi._decode_pbm(b"P4\n10 2\n\x00")

    def test_metadata_compare(self):
        with tempfile.TemporaryDirectory() as temp:
            first = Path(temp) / "a.prn"
            second = Path(temp) / "b.prn"
            first.write_bytes(gdi.synthetic_capture())
            second.write_bytes(gdi.synthetic_capture())
            result = gdi.compare(first, second, None)
        self.assertFalse(result["decoded"])
        self.assertEqual(len(result["capture_sha256"]), 64)

    def test_unknown_jbig_options_rejected(self):
        data = bytearray(gdi.synthetic_capture())
        report, _ = gdi.inspect_capture(bytes(data))
        report["pages"][0]["jbig"][0]["options"] = "0xff"
        with self.assertRaises(gdi.GdiError):
            gdi.validate(bytes(data), report)


if __name__ == "__main__":
    unittest.main()
