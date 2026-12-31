// Execute the production thread creator with a fragmented ESP-IDF heap model.
// The test injects the actual functions into policy_under_test.h at build time.
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define ESP_PLATFORM 1
#define CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY 1
#define ESP_OK 0
#define ESP_ERR_NOT_FOUND 1
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_SPIRAM 2
#define MALLOC_CAP_8BIT 4
#define PTHREAD_CREATE_DETACHED 1
#define LOGW(...) ((void)0)

typedef int esp_err_t;
typedef struct { unsigned stack_alloc_caps; const char *thread_name; } esp_pthread_cfg_t;
typedef struct { size_t stack; int detached; } test_attr;
#define pthread_attr_t test_attr
#define pthread_t int
static esp_pthread_cfg_t current;
static int calls, external, no_cfg, reject_cfg, reject_create;
static size_t largest;
static esp_pthread_cfg_t esp_pthread_get_default_config(void) {
    return (esp_pthread_cfg_t){MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, NULL};
}
static int esp_pthread_get_cfg(esp_pthread_cfg_t *out) {
    if (no_cfg) return ESP_ERR_NOT_FOUND;
    *out = current;
    return ESP_OK;
}
static int esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg) {
    if (reject_cfg) return ENOMEM;
    current = *cfg;
    return ESP_OK;
}
static int heap_caps_get_total_size(int caps) {
    assert(caps == MALLOC_CAP_SPIRAM);
    return external ? 8 * 1024 * 1024 : 0;
}
static int pthread_attr_init(test_attr *a) { *a = (test_attr){0}; return 0; }
static int pthread_attr_setstacksize(test_attr *a, size_t n) { a->stack = n; return 0; }
static int pthread_attr_setdetachstate(test_attr *a, int value) { a->detached = value; return 0; }
static int pthread_attr_destroy(test_attr *a) { (void)a; return 0; }
static void *scan_thread(void *arg) { return arg; }
static int pthread_create(int *th, test_attr *attr, void *(*fn)(void *), void *arg) {
    (void)th;
    assert(fn == scan_thread && !arg && attr->detached && attr->stack >= 20 * 1024);
    ++calls;
    if (current.stack_alloc_caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
        if (attr->stack > largest) return ENOMEM;
    } else {
        assert(external && current.stack_alloc_caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    return reject_create ? EAGAIN : 0;
}

#include "policy_under_test.h"

int main(void) {
    // .151: 30,799 bytes total internal free but only 19,456 contiguous.
    current = esp_pthread_get_default_config();
    current.thread_name = "caller";
    largest = 19456;
    external = 1;
    assert(create_scan_worker() == 0 && calls == 1);
    assert(current.stack_alloc_caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) && !strcmp(current.thread_name, "caller"));
    reject_create = 1;
    assert(create_scan_worker() != 0 && calls == 2);
    assert(current.stack_alloc_caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) && !strcmp(current.thread_name, "caller"));
    reject_create = 0;
    reject_cfg = 1;
    assert(create_scan_worker() != 0 && calls == 2);
    reject_cfg = 0;
    no_cfg = 1;
    assert(create_scan_worker() == 0 && calls == 3);
    assert(current.stack_alloc_caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) && !current.thread_name);
    external = 0;
    assert(create_scan_worker() != 0);
    largest = 120 * 1024; // QEMU without PSRAM
    assert(create_scan_worker() == 0);

    const char *writes[] = {"/setup/connect", "/setup/connect?x=1", "/api/settings/network", "/api/settings/led", "/api/settings/print",
        "/api/settings/access", "/api/settings/recovery", "/api/settings/factory-reset",
        "/api/printer-target", "/api/scan-target", "/api/printer-fw",
        "/api/printer-fw/upload", "/api/cups-print", "/api/cups-print?job=1", NULL};
    for (int i = 0; writes[i]; i++) assert(http_touches_flash(writes[i]));
    assert(!http_touches_flash("/scan/last") && !http_touches_flash("/setup/scan"));
    assert(scan_last_jpg_has_id("/scan/last.jpg?id=abc123&from=0"));
    assert(scan_last_jpg_has_id("/scan/last.jpg?from=0&id=abc123#top"));
    assert(!scan_last_jpg_has_id("/scan/last.jpg"));
    assert(!scan_last_jpg_has_id("/scan/last.jpg?from=0"));
    assert(!scan_last_jpg_has_id("/scan/last.jpg?id="));
    assert(!scan_last_jpg_has_id("/scan/last.jpg?id=&from=0"));
    puts("PASS scan worker with 19 KiB internal block, restoration, QEMU fallback and flash dispatch");
}
