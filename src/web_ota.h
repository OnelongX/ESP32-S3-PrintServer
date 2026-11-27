#pragma once
#include "airprint.h"

// Set once before the web server starts. The gate prevents print and scan jobs
// from starting while an authorized upload is active.
void web_ota_init(bool (*enter)(void), void (*leave)(void));
bool web_ota_http(airprint_http_t *h, const char *method, const char *path);
bool web_ota_arm(void);            // physical action only; code printed to local UART
bool web_ota_armed(void);
bool web_ota_busy(void);
