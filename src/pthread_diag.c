// Diagnostic build only (-DPRINTSERVER_PTHREAD_DIAG=ON): names every
// pthread_create caller, including the ones inside ESP-IDF, so a failed task
// creation can be attributed to a caller instead of only "Failed to create
// task!" on the pthread layer. src/CMakeLists.txt adds -Wl,--wrap=pthread_create
// for this build; the default build compiles this file to nothing and links
// unwrapped, so nothing here can change a normal image.
#ifdef PRINTSERVER_PTHREAD_DIAG
#include <pthread.h>
#include <stdint.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*start)(void *), void *arg);

static const char *TAG = "pthread_diag";

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*start)(void *), void *arg)
{
    size_t stack = 0;
    if (attr) pthread_attr_getstacksize(attr, &stack);
    // Sample before the call: a failure is always a heap question, and the
    // numbers afterwards no longer show what the request had to fit into.
    unsigned internal_free = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    unsigned internal_largest = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    unsigned internal_min = (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    unsigned psram_free = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    int rc = __real_pthread_create(thread, attr, start, arg);
    ESP_LOGI(TAG, "entry %p caller %p stack %u rc %d | int free %u largest %u min %u | psram %u | tasks %u",
             (void *)(uintptr_t)start, __builtin_return_address(0), (unsigned)stack, rc,
             internal_free, internal_largest, internal_min, psram_free,
             (unsigned)uxTaskGetNumberOfTasks());
    return rc;
}
#else
// Keep the translation unit non-empty for pedantic builds.
typedef int pthread_diag_unused_t;
#endif
