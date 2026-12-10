#!/usr/bin/env python3
"""Run the host CAPT virtual-printer simulator across all four variants."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SIM = Path(os.environ.get("CAPT_SIM", ROOT / "host" / "capt_sim"))
if os.name == "nt" and not SIM.exists():
    SIM = SIM.with_suffix(".exe")


def packets(data):
    off = 0
    while off < len(data):
        if len(data) - off < 4:
            raise AssertionError("short CAPT command header")
        cmd, size = struct.unpack_from("<HH", data, off)
        if not 4 <= size <= min(16384, len(data) - off):
            raise AssertionError("invalid CAPT command length")
        yield cmd, data[off + 4:off + size]
        off += size


@unittest.skipUnless(SIM.is_file(), "build host/capt_sim first")
class CaptSimTests(unittest.TestCase):
    def run_sim(self, variant, paper, pages):
        with tempfile.TemporaryDirectory(prefix="capt-sim-") as directory:
            out = Path(directory) / "job.capt"
            result = subprocess.run([str(SIM), str(variant), str(paper), str(pages), str(out)],
                                    capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            line = result.stdout.strip().splitlines()[-1]
            report = json.loads(line)
            self.assertEqual(report["failures"], 0, report)
            data = out.read_bytes()
            self.assertEqual(report["bytes"], len(data), report)
            return report, data

    def test_all_variants_and_papers(self):
        golden = {
            (0, 0): (34352, "d3eefb98e18b0803"),
            (0, 1): (33024, "91b7e43e20e9e380"),
            (1, 0): (34334, "91deaffd1ff0c6b9"),
            (1, 1): (33006, "7a8f1270bca2c81a"),
            (2, 0): (34332, "e9e628b7091bdc41"),
            (2, 1): (33004, "323d33121a7b8d02"),
            (3, 0): (34342, "f77b151c03160f88"),
            (3, 1): (33014, "505113fab8d6c96b"),
        }
        for key, expected in golden.items():
            report, data = self.run_sim(*key, 1)
            self.assertEqual((report["bytes"], report["fnv1a"]), expected)
            cmds = [cmd for cmd, _ in packets(data)]
            self.assertEqual(cmds[0], 0xA1A1)
            self.assertEqual(cmds[-1], 0xE0A9)
            self.assertEqual(cmds.count(0xC0A4), 1)
            self.assertEqual(cmds.count(0xE0A7), 1)

    def test_two_page_stream(self):
        report, data = self.run_sim(1, 0, 2)
        cmds = [cmd for cmd, _ in packets(data)]
        self.assertEqual(cmds[-1], 0xE0A9)
        self.assertEqual(cmds.count(0xC0A4), 2)
        self.assertEqual(cmds.count(0xE0A7), 2)
        self.assertEqual(report["pages"], 2)


if __name__ == "__main__":
    unittest.main()
