#include "usb_job_gate.h"

#include "freertos/task.h"

bool usb_job_gate_take(usb_job_gate_t *g, uint32_t ms, usb_job_stop_fn stop, void *ctx)
{
    const unsigned ticket = 0; // address uniquely identifies this live waiter
    const TickType_t start = xTaskGetTickCount(), budget = pdMS_TO_TICKS(ms);
    const TickType_t poll = pdMS_TO_TICKS(50);
    bool queued = false;
    for (;;) {
        bool canceled = (stop && stop(ctx)) || (queued && xTaskGetTickCount() - start >= budget);
        bool acquired = false;
        taskENTER_CRITICAL(&g->lock);
        if (!canceled && !g->owned && (!g->count || (queued && g->waiting[0] == &ticket))) {
            g->owned = acquired = true;
        } else if (!canceled && !queued && budget && g->count < USB_JOB_WAITERS) {
            g->waiting[g->count++] = &ticket;
            queued = true;
        }
        if (queued && (acquired || canceled)) {
            for (unsigned i = 0; i < g->count; i++) {
                if (g->waiting[i] != &ticket) continue;
                for (unsigned j = i + 1; j < g->count; j++) g->waiting[j - 1] = g->waiting[j];
                g->waiting[--g->count] = NULL;
                break;
            }
        }
        taskEXIT_CRITICAL(&g->lock);
        if (acquired || canceled || !queued) return acquired;
        vTaskDelay(poll ? poll : 1);
    }
}

void usb_job_gate_give(usb_job_gate_t *g)
{
    taskENTER_CRITICAL(&g->lock);
    g->owned = false;
    taskEXIT_CRITICAL(&g->lock);
}

unsigned usb_job_gate_waiting(usb_job_gate_t *g)
{
    taskENTER_CRITICAL(&g->lock);
    unsigned count = g->count;
    taskEXIT_CRITICAL(&g->lock);
    return count;
}
