"""Check the actual settings worker dispatch loop under transient memory pressure."""
from pathlib import Path
import subprocess
import tempfile
import unittest

STUB = r"""
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#define ESP_OK 0
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define pdMS_TO_TICKS(n) (n)
#define ESP_LOGW(...)
#define pthread_t int
#define pthread_attr_t int
typedef struct {int stack_alloc_caps;} esp_pthread_cfg_t;
typedef struct {void *h; const char *path,*method; bool handled;} internal_http_t;
static unsigned attempts, writes, delays, failures, remaining;
static bool closed;
#define esp_pthread_get_default_config() ((esp_pthread_cfg_t){0})
#define esp_pthread_set_cfg(c) 0
#define pthread_attr_init(a) 0
#define pthread_attr_setstacksize(a,n) 0
#define pthread_attr_destroy(a) ((void)0)
#define pthread_create(t,a,f,d) (attempts++,remaining ? (remaining--,ENOMEM) : (writes++,(d)->handled=true,0))
#define pthread_join(t,r) ((void)0)
#define vTaskDelay(t) (delays+=t)
#define management_note_worker_failure() (failures++)
#define airprint_http_peer_closed(h) closed
#define airprint_http_send_ex(...) ((void)0)
static bool submit(const char *path,unsigned errors) {
    attempts=writes=delays=failures=0;
    remaining=errors;
    void *h=NULL;
    const char *method="POST";
"""
CASES = r"""
int main(void) {
    const char *p="/api/settings/network";
    assert(submit(p,0) && attempts==1 && writes==1 && !failures);
    assert(submit(p,8) && attempts==9 && writes==1 && delays==1600 && !failures);
    assert(submit(p,9) && attempts==9 && !writes && delays==1600 && failures==1);
    assert(submit("/api/cups-print",1) && attempts==1 && !writes && !delays && !failures);
    closed=true;
    assert(submit(p,1) && attempts==1 && !writes);
}
"""


class SettingsPressure(unittest.TestCase):
    def test_worker_retry(self):
        src = (Path(__file__).resolve().parents[1] / "src/airprint_esp.c").read_text(encoding="utf8")
        start = src.index("    esp_pthread_cfg_t cfg", src.index("static bool web_http("))
        code = src[start:src.index("static bool dev_http(", start)]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "settings.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + code + CASES, text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
