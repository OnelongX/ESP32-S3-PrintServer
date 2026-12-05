#!/usr/bin/env python3
"""Offline regression tests for identity matching and catalog auditing."""
import os
import json
import tempfile
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
MATCHER = Path(os.environ.get("BJL_HOST", ROOT / "host/bjl_host"))


class MatcherCliTests(unittest.TestCase):
    def match(self, *args):
        return subprocess.run([str(MATCHER), "match", *args], capture_output=True, text=True, timeout=15)

    def test_known_usb_id(self):
        r = self.match("04a9", "266a", "")
        self.assertEqual((r.returncode, r.stdout.strip()), (0, "canon-capt-lbp3000"), r.stderr)

    def test_optional_product(self):
        r = self.match("0x04a9", "0", "", "Canon PIXMA MG2580S")
        self.assertEqual((r.returncode, r.stdout.strip()), (0, "canon-mg2500"), r.stderr)

    def test_unknown_is_not_an_error_or_a_default_driver(self):
        r = self.match("04b8", "003b", "")
        self.assertEqual((r.returncode, r.stdout.strip()), (0, "none"), r.stderr)

    def test_capability_argument_is_not_a_shell_command(self):
        r = self.match("0", "0", "MFG:Xerox;CMD:Adobe PostScript 3;MDL:$(false);")
        self.assertEqual((r.returncode, r.stdout.strip()), (0, "generic-ps"), r.stderr)

    def test_complete_spaced_postscript_alias_without_pclxl(self):
        for cmd in ("PostScript 3", "PostScript 3,PCL5E"):
            with self.subTest(cmd=cmd):
                r = self.match("0482", "9990", f"MFG:Kyocera;CMD:{cmd};MDL:ECOSYS P2040dn;")
                self.assertEqual((r.returncode, r.stdout.strip()), (0, "generic-ps"), r.stderr)

    def test_oversized_identity_cannot_disappear_into_a_product_fallback(self):
        for device_id in ("MDL:" + "X" * 100 + ";",
                          "MFG:" + "X" * 100 + ";MDL:MG2500;"):
            with self.subTest(device_id=device_id):
                r = self.match("04a9", "0", device_id, "Canon PIXMA MG2580S")
                self.assertEqual((r.returncode, r.stdout.strip()), (0, "none"), r.stderr)

    def test_reject_invalid_ids_and_arity(self):
        for value in ("", "0x", "10000", "-1", "+1", " 04a9", "04a9z"):
            with self.subTest(value=value):
                r = self.match(value, "0", "")
                self.assertEqual(r.returncode, 2)
        self.assertEqual(self.match("04a9", "266a").returncode, 2)
        self.assertEqual(self.match("0", "0", "", "x", "extra").returncode, 2)


class CatalogAuditTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)

    def write(self, name, xml):
        p = self.directory / name
        p.write_text(xml, encoding="utf-8")
        return p

    def test_source_records_are_audited_not_installed(self):
        from audit_printer_catalog import audit
        self.write("Xerox.xml", """<printer><make>Xerox</make><model>Phaser 4510B</model>
          <autodetect><general><manufacturer>Xerox</manufacturer><model>Phaser 4510B</model>
          <commandset>Adobe PostScript 3</commandset></general></autodetect><driver>Postscript</driver></printer>""")
        self.write("Epson.xml", """<printer><make>Epson</make><model>Unknown</model>
          <autodetect><usb><ieee1284>MFG:EPSON;CMD:ESCPL2,BDC,D4;MDL:Unknown;</ieee1284></usb></autodetect>
          <driver>gutenprint</driver></printer>""")
        self.write("Missing.xml", "<printer><make>Other</make><model>Unknown</model></printer>")
        result = audit(self.directory, MATCHER)
        self.assertEqual(result["summary"], {"total": 3, "matched": 1, "unmatched": 1, "missing_identity": 1, "error": 0})
        records = {r["source"]: r for r in result["records"]}
        self.assertEqual(records["Xerox.xml"]["matched_driver"], "generic-ps")
        self.assertEqual(records["Xerox.xml"]["upstream_driver"], "Postscript")
        self.assertIsNone(records["Epson.xml"]["matched_driver"])
        self.assertEqual(len(records["Xerox.xml"]["sha256"]), 64)
        self.assertEqual(result, audit(self.directory, MATCHER))

    def test_usb_identity_precedes_general_and_no_missing_fields_are_inferred(self):
        from audit_printer_catalog import identity
        import xml.etree.ElementTree as ET
        node = ET.fromstring("""<printer><make>Xerox</make><model>Test</model><autodetect>
          <general><commandset>POSTSCRIPT</commandset></general>
          <usb><manufacturer>Xerox</manufacturer><model>USB Test</model><commandset>PCLXL</commandset></usb>
          </autodetect></printer>""")
        self.assertEqual(identity(node), "MFG:Xerox;MDL:USB Test;CMD:PCLXL;")
        self.assertIsNone(identity(ET.fromstring("<printer><make>Xerox</make><model>Test</model></printer>")))

    def test_transport_fields_are_not_combined_or_used_as_extra_commands(self):
        from audit_printer_catalog import identity
        import xml.etree.ElementTree as ET
        node = ET.fromstring("""<printer><autodetect>
          <general><commandset>POSTSCRIPT</commandset></general>
          <usb><manufacturer>Epson</manufacturer></usb></autodetect></printer>""")
        self.assertEqual(identity(node), "MFG:Epson;")
        node = ET.fromstring("""<printer><autodetect><usb>
          <manufacturer>Epson;CMD:POSTSCRIPT</manufacturer>
          </usb></autodetect></printer>""")
        with self.assertRaises(ValueError):
            identity(node)

    @unittest.skipIf(os.name == "nt", "POSIX executable fixture")
    def test_matcher_failure_and_invalid_output_are_errors(self):
        from audit_printer_catalog import audit
        self.write("one.xml", "<printer><autodetect><general><commandset>PS</commandset></general></autodetect></printer>")
        matcher = self.directory / "matcher"
        for body in ("exit 1", "printf 'generic-ps\\nextra\\n'", "exit 0", "printf 'garbage!\\n'"):
            with self.subTest(body=body):
                matcher.write_text("#!/bin/sh\n" + body + "\n", encoding="utf-8")
                matcher.chmod(0o700)
                result = audit(self.directory, matcher)
                self.assertEqual(result["summary"]["error"], 1)
                self.assertEqual(result["summary"]["matched"], 0)

    def test_malformed_xml_is_a_failure_not_a_missing_identity(self):
        from audit_printer_catalog import audit
        self.write("bad.xml", "<printer>")
        result = audit(self.directory, MATCHER)
        self.assertEqual(result["summary"]["error"], 1)
        self.assertEqual(result["summary"]["missing_identity"], 0)
        self.assertIn("error", result["records"][0])

    def test_unknown_xml_encoding_does_not_stop_the_remaining_records(self):
        from audit_printer_catalog import audit
        self.write("bad.xml", '<?xml version="1.0" encoding="NO-SUCH-CODEC"?><printer/>')
        self.write("good.xml", "<printer><autodetect><general><commandset>PS</commandset></general></autodetect></printer>")
        result = audit(self.directory, MATCHER)
        self.assertEqual(result["summary"], dict(total=2, matched=1, unmatched=0, missing_identity=0, error=1))
        r = subprocess.run([os.sys.executable, str(ROOT / "tools/audit_printer_catalog.py"),
                            str(self.directory), "--matcher", str(MATCHER)], capture_output=True, text=True, timeout=15)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual(json.loads(r.stdout)["summary"], result["summary"])

    def test_missing_directory_empty_catalog_and_missing_matcher_are_rejected(self):
        from audit_printer_catalog import audit
        for folder, matcher in ((self.directory / "missing", MATCHER), (self.directory, MATCHER)):
            with self.subTest(folder=folder), self.assertRaises(ValueError):
                audit(folder, matcher)
        self.write("one.xml", "<printer/>")
        with self.assertRaises(ValueError):
            audit(self.directory, self.directory / "missing-matcher")

    def test_cli_report_and_exit_status(self):
        self.write("bad.xml", "<printer>")
        r = subprocess.run([os.sys.executable, str(ROOT / "tools/audit_printer_catalog.py"),
                            str(self.directory), "--matcher", str(MATCHER)], capture_output=True, text=True, timeout=15)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual(json.loads(r.stdout)["summary"]["error"], 1)


if __name__ == "__main__":
    unittest.main()
