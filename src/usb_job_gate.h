#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"

#define USB_JOB_WAIT_MS 90000u
#define USB_JOB_WAITERS 3

typedef bool (*usb_job_stop_fn)(void *ctx);
typedef struct {
    portMUX_TYPE lock;
    bool owned;
    unsigned count;
    const void *waiting[USB_JOB_WAITERS];
} usb_job_gate_t;
#define USB_JOB_GATE_INIT { .lock = portMUX_INITIALIZER_UNLOCKED }

// FIFO among waiting requests, with no payload spool. A non-waiting caller
// (e.g. firmware maintenance) never jumps ahead of a queued request.
bool usb_job_gate_take(usb_job_gate_t *g, uint32_t ms, usb_job_stop_fn stop, void *ctx);
void usb_job_gate_give(usb_job_gate_t *g);
// Number of live waiters. The owner is not counted.
unsigned usb_job_gate_waiting(usb_job_gate_t *g);
