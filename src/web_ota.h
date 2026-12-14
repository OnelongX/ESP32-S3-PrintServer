#pragma once
#include "airprint.h"

// Set once before the web server starts. The gate prevents print and scan jobs
// from starting while an authorized upload is active.
void web_ota_init(bool (*enter)(void), void (*leave)(void));
bool web_ota_http(airprint_http_t *h, const char *method, const char *path);
bool web_ota_arm(void);            // physical action only; code printed to local UART
bool web_ota_armed(void);
bool web_ota_busy(void);
void web_ota_refresh_status(void);
unsigned web_ota_worker_failures(void);

// Internal outbound cloud client only: same signature, slot and job gate as LAN OTA.
// A stuck cloud download must not keep the maintenance gate closed.
void web_ota_force_release(void);
const char *web_ota_signed_stream(size_t total, bool (*reader)(void *, void *, size_t, int64_t),
                                  bool (*finish)(void *), void *ctx);
// Recovery portal: accepts any signed release, including the running version.
const char *web_ota_signed_recovery(size_t total, bool (*reader)(void *, void *, size_t, int64_t),
                                    bool (*finish)(void *), void *ctx);
bool web_ota_consume_code(const uint8_t digits[8]);
