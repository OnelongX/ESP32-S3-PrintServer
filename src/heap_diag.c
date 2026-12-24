// Diagnostic only: attribute internal-heap pressure to a code phase. Off by
// default; see src/CMakeLists.txt (PRINTSERVER_HEAP_DIAG).
#include "heap_diag.h"
#ifdef PRINTSERVER_HEAP_DIAG
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"

void heap_diag_note(const char *tag)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI("heap_diag", "%s: int free %u largest %u min %u | psram free %u largest %u",
             tag,
             (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

void heap_diag_stack(const char *tag, const void *sp)
{
    ESP_LOGI("heap_diag", "%s: stack %p internal=%d", tag, sp, (int)esp_ptr_internal(sp));
}
#else
typedef int heap_diag_unused_t;
#endif
