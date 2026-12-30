"""Offline checks for the HP DeskJet 1110/1210 and Laser MFP 1136 profiles.

The DeskJet check is structural: it confirms the PCL3GUI2 framing, the
6602 decoded 600 dpi rows and non-empty Mode 10 commands. It is not a
physical print or an independent Mode 10 decompressor. The Laser MFP 1136
fixture is independently decoded from the QPDL 0x11 bands.
"""
import os
import re
import struct
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOST = ROOT / "host"
sys.path.insert(0, str(ROOT / "tools"))
import ml1915_qpdl_verify  # noqa: E402


def exe(path):
    return path.with_suffix(".exe") if os.name == "nt" and not path.suffix else path


class HpProfilesTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out = HOST / "out"
        cls.out.mkdir(exist_ok=True)

    @unittest.skipUnless(exe(HOST / "ml1915_qpdl_host").is_file(), "build host/ml1915_qpdl_host first")
    def test_hp1136_qpdl_1200_special_bandwidth(self):
        out = self.out / "hp1136-a4.bin"
        r = subprocess.run([str(exe(HOST / "ml1915_qpdl_host")), str(out), "hp1136"], capture_output=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        pages = ml1915_qpdl_verify.inspect(out.read_bytes(), dpi=1200, hp1136=True)
        self.assertEqual([(p["version"], p["planes"], p["dpi"], p["bands"], p["black"]) for p in pages],
                         [(3, 1, (1200, 1200), 2, 44800)] * 2)
        self.assertEqual([p["box"] for p in pages], [(84, 37, 404, 177), (984, 37, 1304, 177)])

    @unittest.skipUnless(exe(HOST / "bjl_host").is_file(), "build host/bjl_host first")
    def test_hp1136_matches_only_with_model_and_spl(self):
        matcher = str(exe(HOST / "bjl_host"))
        exact = subprocess.run([matcher, "match", "03f0", "079e",
                                "MFG:HP;MDL:HP Laser MFP 1136-1139 1188;CMD:SPL,URF,FWV,PIC,EXT;"],
                               capture_output=True, text=True)
        self.assertEqual(exact.returncode, 0, exact.stderr)
        self.assertEqual(exact.stdout.strip(), "hp-laser-mfp-1136-1188")
        other = subprocess.run([matcher, "match", "03f0", "079e",
                                "MFG:HP;MDL:HP Laser MFP 136a;CMD:PCLXL;"],
                               capture_output=True, text=True)
        self.assertEqual(other.returncode, 0, other.stderr)
        self.assertNotEqual(other.stdout.strip(), "hp-laser-mfp-1136-1188")

    @unittest.skipUnless(exe(HOST / "hp1110_host").is_file(), "build host/hp1110_host first")
    def test_hp1110_pcl3gui2_framing(self):
        out = self.out / "hp1110-test.prn"
        r = subprocess.run([str(exe(HOST / "hp1110_host")), str(out)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        data = out.read_bytes()
        prefix = b"\x1b" b"E\x1b%-12345X@PJL ENTER LANGUAGE=PCL3GUI\n"
        self.assertTrue(data.startswith(prefix))
        self.assertIn(b"\x1b&l26A", data)
        self.assertIn(b"\x1b*t600R\x1b*r4822S", data)
        self.assertIn(b"\x1b*g12W\x06\x07\x00\x01\x02X\x02X\n\x01 \x01", data)
        pos = data.index(b"\x1b*r1A") + 5
        m = re.match(rb"\x1b\*p0Y", data[pos:])
        self.assertTrue(m)
        pos += m.end()
        lengths = []
        while pos < len(data):
            m = re.match(rb"\x1b\*b(\d+)W", data[pos:pos + 24])
            if not m:
                break
            n = int(m.group(1))
            lengths.append(n)
            pos += m.end() + n
        self.assertEqual(len(lengths), 6602)
        self.assertGreater(sum(lengths), 1000)
        self.assertGreater(lengths.count(0), 6000)
        self.assertEqual(data[pos:], b"\x1b*rC\x0c\x1bE\x1b%-12345X")

    @unittest.skipUnless(exe(HOST / "bjl_host").is_file(), "build host/bjl_host first")
    def test_hp1110_matches_observed_identity(self):
        r = subprocess.run([str(exe(HOST / "bjl_host")), "match", "03f0", "df11",
                            "MFG:HP;MDL:DeskJet 1110 series;CMD:PCL3GUI,PJL,Automatic,DW-PCL,DESKJET,DYN;"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "hp-deskjet1110")

    @unittest.skipUnless(exe(HOST / "bjl_host").is_file(), "build host/bjl_host first")
    def test_hp1210_matches_pcl3gui_identity(self):
        for model in ("DeskJet 1210", "DeskJet 1200 series", "DeskJet Ink Advantage 1200 series"):
            r = subprocess.run([str(exe(HOST / "bjl_host")), "match", "03f0", "0000",
                                f"MFG:HP;MDL:{model};CMD:PCL3GUI,PJL,Automatic,DW-PCL,DESKJET,DYN;"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), "hp-deskjet1110")

            wrong = subprocess.run([str(exe(HOST / "bjl_host")), "match", "03f0", "0000",
                                    f"MFG:HP;MDL:{model};CMD:ESC/P;"],
                                   capture_output=True, text=True)
            self.assertEqual(wrong.returncode, 0, wrong.stderr)
            self.assertNotEqual(wrong.stdout.strip(), "hp-deskjet1110")

        legacy = subprocess.run([str(exe(HOST / "bjl_host")), "match", "03f0", "0000",
                                 "MFG:HP;MDL:DeskJet 1200C;CMD:MLC,PCL,PJL;"],
                                capture_output=True, text=True)
        self.assertEqual(legacy.returncode, 0, legacy.stderr)
        self.assertEqual(legacy.stdout.strip(), "generic-pcl5e")

    @unittest.skipUnless(exe(HOST / "bjl_host").is_file(), "build host/bjl_host first")
    def test_hp2130_and_2135_match_only_pcl3gui(self):
        matcher = str(exe(HOST / "bjl_host"))
        for model in ("DeskJet 2130", "DeskJet 2135", "DeskJet Ink Advantage 2136", "DeskJet Ink Advantage 2138"):
            good = subprocess.run([matcher, "match", "03f0", "0000",
                                   f"MFG:HP;MDL:{model};CMD:PCL3GUI,PJL;"],
                                  capture_output=True, text=True)
            self.assertEqual(good.returncode, 0, good.stderr)
            self.assertEqual(good.stdout.strip(), "hp-deskjet1110")
            bad = subprocess.run([matcher, "match", "03f0", "0000",
                                  f"MFG:HP;MDL:{model};CMD:XPS;"],
                                 capture_output=True, text=True)
            self.assertEqual(bad.returncode, 0, bad.stderr)
            self.assertNotEqual(bad.stdout.strip(), "hp-deskjet1110")

    @unittest.skipUnless(exe(HOST / "bjl_host").is_file(), "build host/bjl_host first")
    def test_hp107_and_136_qpdl_profiles(self):
        matcher = str(exe(HOST / "bjl_host"))
        cases = (("8c4a", "HP Laser 107w"), ("f32a", "HP Laser MFP 136w"))
        for pid, model in cases:
            r = subprocess.run([matcher, "match", "03f0", pid,
                                f"MFG:HP;MDL:{model};CMD:SPL,QPDL;"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), "hp-qpdl3-jbig1")


if __name__ == "__main__":
    unittest.main()
