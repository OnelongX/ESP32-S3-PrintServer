"""Compile the firmware's print admission loop with a deterministic USB gate."""
from pathlib import Path
import subprocess
import tempfile
import unittest

STUB = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef uint32_t TickType_t;
typedef int esp_err_t;
typedef bool (*usb_job_stop_fn)(void *);
enum { ESP_OK, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE };
#define pdMS_TO_TICKS(x) (x)
#define pdTICKS_TO_MS(x) (x)
static unsigned ticks, claims, ready_at;
static bool owned, connected, busy;
static unsigned xTaskGetTickCount(void) { return ticks; }
static void vTaskDelay(unsigned n) { assert(!owned && n); ticks += n; }
static bool usb_printer_connected(void) { return connected; }
static bool printer_fw_ready_for_jobs(void) { return connected && ticks >= ready_at; }
static bool claim_device(unsigned ms, usb_job_stop_fn stop, void *ctx) {
    assert(!owned);
    claims++;
    if (busy) return false;
    connected = owned = true;
    return true;
}
static void release_claim(void) { assert(owned); owned = false; }
static bool cancel(void *ctx) { return ticks >= 50; }
"""
TEST = r"""
int main(void) {
    connected = true;
    assert(claim_print_device(false,0,NULL,NULL)==ESP_OK && owned);
    release_claim();
    busy = true;
    assert(claim_print_device(false,0,NULL,NULL)==ESP_ERR_INVALID_STATE && !owned);
    busy = false;
    ready_at = 100;
    claims = 0;
    assert(claim_print_device(false,0,NULL,NULL)==ESP_ERR_TIMEOUT && !claims);
    assert(claim_print_device(true,0,NULL,NULL)==ESP_OK && owned);
    release_claim();
    claims = 0;
    assert(claim_print_device(false,200,NULL,NULL)==ESP_OK && claims==1 && ticks==100);
    release_claim();
    connected = false;
    ticks = claims = 0;
    assert(claim_print_device(false,200,NULL,NULL)==ESP_OK && claims==2 && ticks==100);
    release_claim();
    ticks = 0;
    assert(claim_print_device(false,75,NULL,NULL)==ESP_ERR_TIMEOUT && ticks==75 && !owned);
    ticks = 0;
    assert(claim_print_device(false,200,cancel,NULL)==ESP_ERR_TIMEOUT && ticks==50 && !owned);
}
"""


class PrintAdmission(unittest.TestCase):
    def test_cold_boot_and_handback(self):
        path = Path(__file__).resolve().parents[1] / "src/usb_printer.c"
        source = path.read_text(encoding="utf8")
        loop = source[source.index("static esp_err_t claim_print_device("):
                      source.index("static esp_err_t begin_print(")]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "claim.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + loop + TEST, text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
