"""Run production OTA dispatch with deterministic thread failures and boot state."""
from pathlib import Path
import subprocess
import tempfile
import unittest

STUB = r"""
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <assert.h>
#define ESP_LOGW(...)
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define ESP_OK 0
#define ESP_OTA_IMG_UNDEFINED -1
#define ESP_OTA_IMG_PENDING_VERIFY 1
#define ESP_OTA_IMG_VALID 2
typedef int esp_ota_img_states_t;
typedef int airprint_http_t;
typedef struct {int stack_alloc_caps;} esp_pthread_cfg_t;
typedef struct {char version[32];} app_t;
typedef struct {const char *label;} esp_partition_t;
static app_t app={"0.4.47"};
static esp_partition_t part={"ota_0"};
static int reads, workers, failure, boot=1, s_enter=1, response;
static char message[128];
static bool uploading;
static void reply(int *h,const char *code,const char *text) {
    response=code[0]; strcpy(message,text);
}
#define esp_app_get_description() (&app)
#define esp_ota_get_running_partition() (&part)
#define esp_ota_get_state_partition(p,s) (reads++, *(s)=boot, ESP_OK)
#define web_ota_busy() uploading
#define web_ota_armed() false
#define esp_pthread_get_default_config() ((esp_pthread_cfg_t){0})
#define esp_pthread_set_cfg(c) (failure==1)
#define pthread_attr_t int
#define pthread_t int
#define pthread_attr_init(a) (failure==2)
#define pthread_attr_setstacksize(a,n) (failure==3)
#define pthread_attr_destroy(a) ((void)0)
#define pthread_create(t,a,f,d) (workers++,failure==4)
#define pthread_join(t,r) ((void)0)
typedef struct {int *h; const char *method,*path; bool handled;} ota_dispatch_t;
"""
TEST = r"""
int main(void) {
    s_slot=part.label;
    web_ota_refresh_status();
    assert(web_ota_http(NULL,"GET","/update/status"));
    assert(!strcmp(message,"0.4.47\nota_0\npending\nlocked\n"));
    boot=2;
    web_ota_refresh_status();
    for (failure=1;failure<=4;failure++) {
        assert(web_ota_http(NULL,"POST","/update/signed") && response=='5');
        assert(web_ota_worker_failures()==failure);
        for (int i=0;i<250;i++) {
            assert(web_ota_http(NULL,"GET","/update/status") && response=='2');
            assert(!strcmp(message,"0.4.47\nota_0\nvalid\nlocked\n"));
        }
    }
    uploading=true;
    assert(web_ota_http(NULL,"GET","/update/status"));
    assert(strstr(message,"uploading"));
    assert(reads==2 && workers==1);
}
"""


class OtaStatus(unittest.TestCase):
    def test_memory_pressure(self):
        s = (Path(__file__).resolve().parents[1] / "src/web_ota.c").read_text(encoding="utf8")
        code = (s[s.index("static atomic_uint s_worker_failures"):s.index("static portMUX_TYPE s_mux")]
                + s[s.index("static void status("):s.index("static bool read_exact(")]
                + s[s.index("bool web_ota_http("):])
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "status.exe"
            subprocess.run(["gcc", "-std=c11", "-x", "c", "-", "-o", str(exe)],
                           input=STUB + code + TEST, text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
