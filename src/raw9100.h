#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    esp_err_t (*begin)(uint32_t stall_ms);
    bool (*ready)(void);
    esp_err_t (*write)(const uint8_t *data, size_t len);
    esp_err_t (*flush)(void);
    void (*end)(bool abort_job);
    bool (*capt)(void);
    int (*read_reply)(uint8_t *buf, size_t cap, uint32_t timeout_ms);
    bool (*hp_bidi)(void);
    unsigned (*out_bytes)(void);
} raw9100_backend_t;

// NULL uses the USB printer. The emulator supplies a test backend.
esp_err_t raw9100_start(const raw9100_backend_t *backend);
