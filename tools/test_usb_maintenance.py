"""Native checks for the firmware's OTA/maintenance lock ordering."""
from pathlib import Path
import subprocess
import tempfile
import unittest

STUB = r"""
#include <stdbool.h>
#include <assert.h>
static int held, blocked;
static bool take(int n) {
    assert(held == n-1);
    if (blocked == n) return false;
    held++;
    return true;
}
static void give(int n) { assert(held == n); held--; }
#define usbip_maintenance_begin() take(1)
#define usb_printer_maintenance_begin() take(2)
#define net_printer_maintenance_begin() take(3)
#define usbip_maintenance_end() give(1)
#define usb_printer_maintenance_end() give(2)
#define net_printer_maintenance_end() give(3)
"""
CASES = r"""
int main(void) {
    for (blocked=1; blocked<=3; ++blocked) {
        assert(!device_maintenance_begin());
        assert(held == 0);
    }
    blocked=0;
    assert(device_maintenance_begin() && held==3);
    device_maintenance_end();
    assert(held==0);
}
"""


class MaintenanceGate(unittest.TestCase):
    def test_release_after_partial_acquisition(self):
        source = (Path(__file__).resolve().parents[1] / "src/main.c").read_text(encoding="utf8")
        code = source[source.index("static bool device_maintenance_begin(void)"):
                      source.index("static bool services_healthy(void)")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "maintenance.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + code + CASES, text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
