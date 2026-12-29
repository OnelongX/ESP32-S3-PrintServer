#!/usr/bin/env python3
"""Host-only parser tests, without the optional captdriver dependency."""
import struct
import unittest

from lbp3000_raster_verify import expected_pixels, pages, verify_controls


def packet(cmd, data=b''):
    return struct.pack('<HH', cmd, len(data) + 4) + data


def params(geometry=(120, 96, 592, 6776, 4960, 7014)):
    page = bytes(22) + struct.pack('<6H', *geometry) + bytes(6)
    return packet(0xd0a9, packet(0xd0a0, page) + packet(0xd0a4, bytes.fromhex('0104010100f98000'))
                  + packet(0xd0a1) + packet(0xd0a2))


def fixture_page(data=b'band-1'):
    return params() + packet(0xc0a0, data[:2]) + packet(0xc0a0, data[2:]) + packet(0xc0a4)


class Lbp3000RasterTest(unittest.TestCase):
    def test_collect_pages_not_packets(self):
        capture = packet(0xa1a1) + fixture_page() + packet(0xe0a7) + fixture_page(b'band-2')
        self.assertEqual(list(pages(capture)), [b'band-1', b'band-2'])

    def test_reject_malformed_capture(self):
        valid = fixture_page() * 2
        for capture in (valid[:-1], valid + b'\0', fixture_page(), valid + fixture_page(),
                        b'\xa9\xd0\x03\x00', packet(0xc0a0, b'a') + valid,
                        params((120, 96, 608, 6776, 4960, 7014)) + valid, params() + valid,
                        valid.replace(params(), params((118, 118, 592, 6780, 4961, 7016))),
                        params() + packet(0xc0a4) + valid, b'\0' * (128 * 1024 + 1)):
            with self.subTest(n=len(capture)), self.assertRaises(ValueError):
                list(pages(capture))

    def test_control_contract(self):
        def setup(flag, number):
            data = bytearray(72)
            struct.pack_into('<H', data, 4, number)
            data[16:20] = bytes((flag, 1, 0x34, 0x12))
            return packet(0xe1a1, data)

        prologue = (packet(0xa1a1) + packet(0xe0a0) + packet(0xa3a2)
                    + packet(0xa2a0, bytes(8)) + setup(1, 0)
                    + packet(0xe0a6, bytes(2)) + packet(0xe0a3) + packet(0xe0a2) + packet(0xe0a4)
                    + packet(0xe0a5, bytes.fromhex('eedbeaad') + bytes(12)))
        def finish_page(number):
            return (fixture_page() + packet(0xa0a8) + setup(2, number)
                    + packet(0xe0a7, struct.pack('<H', number)) + setup(6, number))

        valid = prologue + finish_page(8) + finish_page(9) + setup(4, 9) + packet(0xe0a9, b'\x34\x12')
        verify_controls(valid)
        for capture in (valid.replace(packet(0xe0a6, bytes(2)), b''),
                        valid.replace(packet(0xa2a0, bytes(8)), packet(0xa2a0, bytes.fromhex('00001e0000000000'))),
                        valid.replace(setup(2, 9), setup(2, 8)),
                        valid.replace(packet(0xe0a7, b'\x09\0'), packet(0xe0a7, b'\x08\0')),
                        valid[:-2] + b'\x01\0', valid[:-6]):
            with self.subTest(n=len(capture)), self.assertRaises(ValueError):
                verify_controls(capture)

    def test_expected_distinct_black_rectangles(self):
        a, b = expected_pixels(200), expected_pixels(1000)
        self.assertEqual((len(a), len(b)), (592 * 6776,) * 2)
        self.assertNotEqual(a, b)
        for data, x in ((a, 104), (b, 904)):
            self.assertEqual(sum(data.count(byte) * bin(byte).count("1") for byte in set(data) if byte), 320 * 140)
            self.assertEqual(data[126 * 592 + x // 8], 0xff)
            self.assertEqual(data[125 * 592 + x // 8], 0)
            self.assertEqual(data[126 * 592 + x // 8 - 1], 0)


if __name__ == '__main__':
    unittest.main()
