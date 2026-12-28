"""Offline Dell B1163 profile: the QPDL v3 fixture and its independent check.

No printer, no USB and no vendor driver are involved. The fixture renders the
Dell profile through the same QPDL encoder the firmware uses; the verifier
re-decodes the bands and the black-pixel rectangles. Physical acceptance of
this build on the Dell B1163/B1163w still requires a printer.
"""
import os
import struct
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOST = ROOT / "host"
FIXTURE = HOST / "ml1915_qpdl_host"
MATCHER = HOST / "bjl_host"
sys.path.insert(0, str(ROOT / "tools"))
import ml1915_qpdl_verify  # noqa: E402
from test_ipp_async_pdf import ipp, server, wait  # noqa: E402


def exe(path):
    return path.with_suffix(".exe") if os.name == "nt" and not path.suffix else path


class DellB1163StreamTests(unittest.TestCase):
    @unittest.skipUnless(exe(HOST / "airprint_host").is_file(), "build host/airprint_host first")
    def test_ipp_pwg_two_pages(self):
        # Replay the synthetic rectangles through the real IPP/PWG decoder.
        header = bytearray(1796)
        for offset, value in ((276, 600), (280, 600), (372, 4961), (376, 7016), (384, 8)):
            struct.pack_into(">I", header, offset, value)

        def run(width, color, channels):
            blocks, tail = divmod(width, 128)
            pixel = bytes([color]) * channels
            return (b"\x7f" + pixel) * blocks + (bytes([tail - 1]) + pixel if tail else b"")

        def document(channels):
            struct.pack_into(">4I", header, 388, channels * 8, 4961 * channels, 0, 18 if channels == 1 else 19)
            doc = bytearray(b"RaS2")
            for x in (200, 1000):
                doc += header
                doc += bytes([245, 128])  # 246 white rows
                doc += bytes([139]) + run(x, 255, channels) + run(320, 0, channels) + bytes([128])
                doc += bytes([255, 128]) * 25 + bytes([229, 128])
            return doc

        (HOST / "out").mkdir(exist_ok=True)
        with server(PRINTER_DRIVER="dell-b1163") as port:
            fmt = b"image/pwg-raster"
            # Exercise both Print-Job and Create-Job / Send-Document.
            for index in (1, 2):
                if index == 1:
                    job = ipp(port, 2, doc=document(1), fmt=fmt, chunked=True)
                else:
                    job = ipp(port, 5, fmt=fmt)
                    ipp(port, 6, job["job-id"], document(3), fmt=fmt)
                wait(port, job["job-id"], 9)
                out = HOST / "out" / f"job-{index}.prn"
                ml1915_qpdl_verify.inspect(out.read_bytes(), dell=True)

    @unittest.skipUnless(exe(FIXTURE).is_file(), "build host/ml1915_qpdl_host first")
    def test_qpdl_v3_stream(self):
        for case in ("a4", "letter", "blank"):
            with self.subTest(case=case):
                out = HOST / "out" / f"b1163-{case}.bin"
                out.parent.mkdir(exist_ok=True)
                args = [] if case == "a4" else [case]
                subprocess.run([str(exe(FIXTURE)), str(out), "b1163", *args], check=True)
                ml1915_qpdl_verify.inspect(out.read_bytes(), dell=True, letter=case == "letter", blank=case == "blank")

    @unittest.skipUnless(exe(FIXTURE).is_file(), "build host/ml1915_qpdl_host first")
    def test_samsung_xerox_still_share_their_own_profile(self):
        out = HOST / "out" / "ml1915-compare.bin"
        out.parent.mkdir(exist_ok=True)
        streams = []
        for args in ([], ["family"], ["xerox"]):
            subprocess.run([str(exe(FIXTURE)), str(out), *args], check=True)
            streams.append(out.read_bytes())
        ml1915_qpdl_verify.inspect(streams[0], model=True)
        self.assertEqual(streams[0], streams[1])
        self.assertEqual(streams[0], streams[2])

    @unittest.skipUnless(exe(MATCHER).is_file(), "build host/bjl_host first")
    def test_selected_by_ieee1284_model(self):
        # IEEE 1284 identity observed on a real B1163 through a cloud report.
        result = subprocess.run([str(exe(MATCHER)), "match", "0", "0",
                                 "MFG:Dell;MDL:B1163 Mono MFP;CMD:SPL,FWV,EXT;"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "dell-b1163")

    @unittest.skipUnless(exe(MATCHER).is_file(), "build host/bjl_host first")
    def test_selected_by_usb_id(self):
        # 413c:523e is the Dell B1163 pair seen in the same cloud report.
        result = subprocess.run([str(exe(MATCHER)), "match", "413c", "523e", ""],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "dell-b1163")


if __name__ == "__main__":
    unittest.main()
