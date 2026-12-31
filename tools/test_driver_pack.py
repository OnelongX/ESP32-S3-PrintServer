"""End-to-end tests for OPD1 driver pack compiler/signer and C parser parity."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SIGNER = ROOT / "tools" / "sign_driver_pack.py"
FLEET_SPEC = ROOT / "docs" / "driver-packs" / "fleet-v1.json"


class DriverPackTests(unittest.TestCase):
    def test_signer_self_test(self):
        subprocess.run([sys.executable, str(SIGNER), "--self-test"], check=True)

    def test_fleet_v1_compile_and_c_verify(self):
        with tempfile.TemporaryDirectory() as tmp:
            out_bin = Path(tmp) / "fleet-v1.unsigned.bin"
            subprocess.run(
                [sys.executable, str(SIGNER), "--spec", str(FLEET_SPEC),
                 "--compose-unsigned", str(out_bin)],
                check=True,
            )
            self.assertTrue(out_bin.exists())
            self.assertLessEqual(out_bin.stat().st_size, 4096)

            subprocess.run(
                [sys.executable, str(SIGNER), "--inspect", str(out_bin)],
                check=True,
                stdout=subprocess.DEVNULL,
            )

            host_exe = os.environ.get("DRIVER_PACK_HOST")
            if host_exe and Path(host_exe).exists():
                subprocess.run([host_exe, "--verify-pack", str(out_bin)], check=True)


if __name__ == "__main__":
    unittest.main()
