"""OnePrint defaults and compatibility contract; never read local device settings."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent


def source(path):
    return (ROOT / path).read_text(encoding="utf-8")


class BrandingTests(unittest.TestCase):
    def generated_config(self, overrides=None):
        # Execute the real generator, but only against a synthetic project.
        with tempfile.TemporaryDirectory(prefix="oneprint-config-") as directory:
            project = Path(directory)
            (project / "tools").mkdir()
            (project / "src").mkdir()
            shutil.copyfile(ROOT / "tools/gen_local_config.py", project / "tools/gen_local_config.py")
            shutil.copyfile(ROOT / ".env.example", project / ".env.example")
            if overrides is not None:
                (project / ".env").write_text(overrides, encoding="utf-8")
            result = subprocess.run([sys.executable, str(project / "tools/gen_local_config.py")],
                                    capture_output=True, text=True, env={**os.environ, "PYTHONUTF8": "1"})
            self.assertEqual(result.returncode, 0, result.stderr)
            return (project / "src/local_config.h").read_text(encoding="utf-8")

    def test_fresh_build_uses_oneprint_discovery_name(self):
        self.assertIn('#define PRINTER_NAME "OnePrint"', self.generated_config())

    def test_fresh_build_uses_oneprint_hostname(self):
        self.assertIn('#define HOSTNAME "oneprint"', self.generated_config())

    def test_synthetic_custom_build_names_still_override_defaults(self):
        generated = self.generated_config('PRINTER_NAME=Customer Printer\nHOSTNAME=customer-printer\n')
        self.assertIn('#define PRINTER_NAME "Customer Printer"', generated)
        self.assertIn('#define HOSTNAME "customer-printer"', generated)

    def test_setup_ssid_keeps_mac_suffix_and_fits_wifi_limit(self):
        wifi = source("src/wifi.c")
        match = re.search(r'"(OnePrint-Setup-%02X%02X%02X)"\s*,\s*mac\[3\],\s*mac\[4\],\s*mac\[5\]', wifi)
        self.assertIsNotNone(match, "setup AP must advertise OnePrint with the existing MAC suffix")
        ssid = match.group(1) % (0x12, 0xAB, 0x00)
        self.assertEqual(ssid, "OnePrint-Setup-12AB00")
        self.assertLessEqual(len(ssid.encode("utf-8")), 32)

    def test_existing_saved_names_still_take_priority(self):
        wifi = source("src/wifi.c")
        self.assertIn('*s_network.hostname ? s_network.hostname : HOSTNAME', wifi)
        self.assertIn('*s_network.name ? s_network.name : PRINTER_NAME', wifi)

    def test_primary_web_branding(self):
        expected = {
            "web/index.html": "<title>OnePrint · 打印工作台</title>",
            "web/src/App.svelte": "· OnePrint`",
            "web/src/components/Brand.svelte": "</svg>OnePrint",
            "web/src/components/Sidebar.svelte": '<span class="grow">OnePrint<small>',
            "web/src/views/WorkbenchView.svelte": "{device.online ? state.model : 'OnePrint'}",
            "web/public/usb-diagnostics.html": "<title>USB 诊断 · OnePrint</title>",
        }
        for path, text in expected.items():
            with self.subTest(path=path):
                self.assertIn(text, source(path))

    def test_setup_and_ota_page_branding(self):
        portal = source("src/wifi_portal.c")
        self.assertIn("<title>无线设置 · OnePrint</title>", portal)
        self.assertIn("OnePrint 热点", portal)
        self.assertIn("<footer>OnePrint · 无线设置</footer>", portal)
        ota = source("src/ota_ui/ota.html")
        self.assertIn("<title>固件更新 · OnePrint</title>", ota)
        self.assertIn("<h1>固件更新</h1>", ota)
        self.assertIn("<strong>OnePrint<small>", ota)

    def test_ota_and_storage_identity_remain_compatible(self):
        self.assertIn("project(usb_host_probe)", source("CMakeLists.txt"))
        ota = source("src/web_ota.c")
        self.assertIn('"ESPPRINT/N16R8/1"', ota)
        self.assertIn('"ESPPRINT/QEMU/1"', ota)
        self.assertIn("Esp32PrintBridge.OTA.P256.v1", source("tools/sign_ota.ps1"))
        store = source("src/wifi_setup_store.c")
        for literal in ('"net_setup"', '"wifi_v2"', '"wifi_v1"', '"ap_pass_v1"'):
            self.assertIn(literal, store)
        self.assertIn("application/x-espprint-settings", source("web/src/views/SettingsView.svelte"))


if __name__ == "__main__":
    unittest.main()
