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
        if not 4 <= size <= min(65536, len(data) - off):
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
            (0, 0): (34332, "7deedc3282f9a051"),
            (0, 1): (33004, "436ee6a96f9bf16a"),
            (1, 0): (35034, "30d11dda104c11dd"),
            (1, 1): (33742, "fd15f152764ff914"),
            (2, 0): (34328, "47ae2f94f5897287"),
            (2, 1): (33000, "c73b9ee46d1faf1c"),
            (3, 0): (34338, "a3cb5a49be844846"),
            (3, 1): (33010, "b32e28d7ac805f15"),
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
