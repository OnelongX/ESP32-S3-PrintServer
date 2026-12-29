#!/usr/bin/env python3
"""Validate the local CAPT evidence ledger, not physical compatibility."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MATCHER = Path(os.environ.get("BJL_HOST", ROOT / "host/bjl_host"))
EXPECTED = {"canon-capt": ("2676", "LBP2900", "v_lbp2900"),
            "canon-capt-lbp3000": ("266a", "LBP3000", "v_lbp3000"),
            "canon-capt-v3": ("26da", "LBP3010", "v_lbp3010"),
            "canon-capt-lbp6000": ("271a", "LBP6000", "v_lbp6000")}


class CaptEvidenceTests(unittest.TestCase):
    def setUp(self):
        path = ROOT / "docs/capt-evidence.json"
        self.assertTrue(path.is_file(), "CAPT evidence ledger is missing")
        self.ledger = json.loads(path.read_text(encoding="utf-8"))

    def test_schema_and_exact_profiles(self):
        self.assertEqual(self.ledger["schema_version"], 1)
        records = self.ledger["profiles"]
        self.assertEqual(len(records), 4)
        self.assertEqual({p["driver_id"] for p in records}, set(EXPECTED))
        self.assertFalse(self.ledger["claims_physical_compatibility"])

    def test_source_hashes_are_current_and_scoped(self):
        self.assertEqual({s["path"] for s in self.ledger["sources"]},
                         {"components/printers/canon_capt.c", "host/capt_host.c"})
        for source in self.ledger["sources"]:
            actual = hashlib.sha256((ROOT / source["path"]).read_bytes()).hexdigest()
            self.assertEqual(source["sha256"], actual, source["path"])
            self.assertTrue(source["provenance"])

    def test_pinned_sources_require_lf_checkout(self):
        # Use an isolated Git index: exported test containers need no .git,
        # and the real working tree/index must never be changed by this test.
        paths = [source["path"] for source in self.ledger["sources"]]
        with tempfile.TemporaryDirectory(prefix="capt-evidence-") as directory:
            root = Path(directory)
            def git(*args):
                return subprocess.run(["git", "-c", "core.autocrlf=true", *args],
                                      cwd=root, capture_output=True, text=True, check=True)
            git("init", "--quiet")
            (root / ".gitattributes").write_bytes((ROOT / ".gitattributes").read_bytes())
            for path in paths:
                target = root / path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes((ROOT / path).read_bytes())
            attributes = git("check-attr", "text", "eol", "--", *paths).stdout
            for path in paths:
                self.assertIn(f"{path}: text: set", attributes)
                self.assertIn(f"{path}: eol: lf", attributes)
                self.assertNotIn(b"\r", (ROOT / path).read_bytes(), path)
            git("add", "--", ".gitattributes", *paths)
            for path in paths:
                (root / path).unlink()
            git("checkout-index", "--all", "--force")
            for path in paths:
                self.assertEqual((ROOT / path).read_bytes(), (root / path).read_bytes(), path)

    def test_identities_match_without_promoting_unobserved_identity(self):
        for p in self.ledger["profiles"]:
            pid, model, variant = EXPECTED[p["driver_id"]]
            self.assertEqual(p["variant"], variant)
            identity = p["identity"]
            self.assertEqual((identity["vid"], identity["pid"], identity["registry_model"]),
                             ("04a9", pid, model))
            self.assertIsNone(identity["observed_ieee1284"])
            self.assertIsNone(identity["observed_usb_product"])
            self.assertEqual(identity["provenance"], "existing-local-driver-registry")
            result = subprocess.run([str(MATCHER), "match", "04a9", pid, ""],
                                    capture_output=True, text=True, timeout=15)
            self.assertEqual((result.returncode, result.stdout.strip()), (0, p["driver_id"]), result.stderr)

    def test_validation_dimensions_remain_independent(self):
        for p in self.ledger["profiles"]:
            validation = p["validation"]
            self.assertEqual(set(validation), {"matching", "encoder_regression", "synthetic_transport",
                                               "independent_reference", "firmware_emulator", "physical"})
            for key in ("matching", "encoder_regression", "synthetic_transport"):
                self.assertEqual(validation[key]["status"], "passed")
                self.assertTrue(validation[key]["evidence"])
            if p["driver_id"] == "canon-capt-lbp3000":
                self.assertEqual(validation["independent_reference"]["status"], "partial")
                self.assertIn("Hi-SCoA", validation["independent_reference"]["evidence"])
                self.assertEqual(validation["firmware_emulator"]["status"], "passed")
                self.assertIn("51081dc4", validation["firmware_emulator"]["evidence"])
            else:
                self.assertEqual(validation["independent_reference"]["status"], "not-established")
                self.assertEqual(validation["firmware_emulator"]["status"], "not-tested")
            self.assertEqual(validation["physical"]["status"], "not-tested")

    def test_conditions_do_not_overclaim_input_or_capabilities(self):
        for p in self.ledger["profiles"]:
            c = p["conditions"]
            self.assertEqual(c["dpi"], [600])
            self.assertEqual(c["advertised_dpi"], [300, 600])
            self.assertEqual(c["papers"], ["A4", "Letter"])
            self.assertEqual(c["output"], "monochrome")
            self.assertEqual(c["path"], "native-public-driver-callbacks")
            self.assertIsNone(c["accepted_physical_firmware"])
            self.assertTrue(p["limitations"])


if __name__ == "__main__":
    unittest.main()
