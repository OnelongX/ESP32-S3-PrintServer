"""Offline Dell B1163 profile: the QPDL v3 fixture and its independent check.

No printer, no USB and no vendor driver are involved. The fixture renders the
Dell profile through the same QPDL encoder the firmware uses; the verifier
re-decodes the bands and the black-pixel rectangles. Physical acceptance of a
Dell B1163/B1163w remains unproven.
"""
import os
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


def exe(path):
    return path.with_suffix(".exe") if os.name == "nt" and not path.suffix else path


class DellB1163StreamTests(unittest.TestCase):
    @unittest.skipUnless(exe(FIXTURE).is_file(), "build host/ml1915_qpdl_host first")
    def test_a4_qpdl_v3_stream(self):
        out = HOST / "out" / "b1163-a4.bin"
        out.parent.mkdir(exist_ok=True)
        result = subprocess.run([str(exe(FIXTURE)), str(out), "b1163"], capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        pages = ml1915_qpdl_verify.inspect(out.read_bytes(), model=True)
        summary = [(p["version"], p["planes"], p["bands"], p["black"]) for p in pages]
        self.assertEqual(summary, [(3, 1, 2, 44800), (3, 1, 2, 44800)])
        self.assertEqual([p["box"] for p in pages], [(88, 141, 408, 281), (888, 141, 1208, 281)])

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
