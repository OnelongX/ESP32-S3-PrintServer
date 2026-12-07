#!/usr/bin/env python3
"""Synthetic offline fixtures; no vendor files, printers or decoder needed."""
import struct
import unittest

from zjstream_inspect import differences, inspect


def fixture(endian=">", width=4961, opts=0x48, pad=2, pages=2):
    def record(kind, p=b"", items=0, reserved=0):
        return struct.pack(endian + "IIIHH", len(p) + 16, kind, items, reserved, 0x5a5a) + p

    def field(key, n):
        return struct.pack(endian + "IHBBI", 12, key, 1, 0, n)

    fields = field(8, 600) + field(9, 600) + field(12, width) + field(17, 4961)
    bih = struct.pack(">BBBBIIIBBBB", 0, 0, 1, 0, 4992, 7016, 128, 0, 0, 3, opts)
    page = (record(2, fields, 4, len(fields)) + record(4, bih) + record(5, b"first")
            + record(5, b"end\xff\x02" + b"\x00" * pad) + record(6) + record(3))
    prefix = b"\x1b%-12345X@PJL JOB NAME=JZJZ\n\x1b%-12345X"
    return prefix + (b"JZJZ" if endian == ">" else b"ZJZJ") + record(0) + page * pages + record(1)


class ZjStreamInspectTest(unittest.TestCase):
    def test_report_big_and_little_endian(self):
        for endian, magic in ((">", "JZJZ"), ("<", "ZJZJ")):
            with self.subTest(endian=endian):
                report = inspect(fixture(endian))
                self.assertEqual(report["magic"], magic)
                self.assertEqual(len(report["pages"]), 2)
                fields = report["pages"][0]["fields"]
                self.assertEqual((fields["dpi_x"], fields["dpi_y"], fields["raster_x"]), (600, 600, 4961))
                block, = report["pages"][0]["jbig"]
                self.assertEqual((block["width"], block["height"], block["options"]), (4992, 7016, "0x48"))
                self.assertEqual((block["bid_records"], block["bid_bytes"], block["last_bid_zero_suffix"]), (2, 12, 2))

    def test_extract_jbig_for_independent_decoder(self):
        images = []
        self.assertEqual(inspect(fixture(), images.append), inspect(fixture()))
        self.assertEqual(len(images), 2)
        self.assertEqual(images[0], images[1])
        self.assertEqual(len(images[0]), 20 + 12)
        self.assertEqual(images[0][20:], b"firstend\xff\x02\0\0")

    def test_compare(self):
        a, b = inspect(fixture()), inspect(fixture(width=4992, opts=0x5c, pad=18, pages=1))
        delta = list(differences(a, b))
        self.assertIn("pages.count: 2 -> 1", delta)
        self.assertIn("pages[1].fields.raster_x: 4961 -> 4992", delta)
        self.assertIn("pages[1].jbig[1].options: 0x48 -> 0x5c", delta)
        self.assertIn("pages[1].jbig[1].last_bid_zero_suffix: 2 -> 18", delta)
        self.assertEqual(list(differences(a, a)), [])

    def test_truncated_or_invalid_record_rejected(self):
        data = fixture()
        start = data.rindex(b"JZJZ") + 4
        malformed = data[:start + 16] + b"\x00\x00\x00\x08" + data[start + 20:]
        for sample in (b"%!PS", data[:start], data[:-1], malformed):
            with self.subTest(sample=sample[:8], length=len(sample)), self.assertRaises(ValueError):
                inspect(sample)


if __name__ == "__main__":
    unittest.main()
