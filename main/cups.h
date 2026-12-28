#pragma once
#include <stddef.h>
#include "cJSON.h"
#include "esp_http_server.h"
void cups_status(cJSON *o);
void cups_start(httpd_handle_t server);
// Physical COM-only diagnostic. No credential or signing key material.
int cups_registration_status(char *json,size_t capacity);
