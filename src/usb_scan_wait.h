// Software timeout is a poll, not a DMA completion. Single worker owns this
// state until job_active is released; only the USB client reaps it on detach.
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct { uint8_t ep; size_t n; } scan_wait_t;
typedef enum { SCAN_WAIT_SUBMIT, SCAN_WAIT_SAME_IN, SCAN_WAIT_CONFLICT } scan_wait_action_t;
static inline scan_wait_action_t scan_wait_next(const scan_wait_t *w, uint8_t ep, size_t n)
{
    if (!w->ep) return SCAN_WAIT_SUBMIT;
    return (ep & 0x80) && ep == w->ep && n == w->n ? SCAN_WAIT_SAME_IN : SCAN_WAIT_CONFLICT;
}
static inline void scan_wait_submitted(scan_wait_t *w, uint8_t ep, size_t n)
{
    w->ep = ep;
    w->n = n;
}
static inline void scan_wait_complete(scan_wait_t *w)
{
    w->ep = 0;
    w->n = 0;
}
