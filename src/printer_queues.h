#pragma once

#include "airprint.h"
#include "printer_target.h"

#define PRINTER_QUEUE_USB 1u
#define PRINTER_QUEUE_MAX_NETWORK 4
#define PRINTER_QUEUE_FORM_MAX 640

void printer_queues_init(const char *bridge_uuid, const printer_driver_t *(*usb_driver)(void),
                         bool (*authorize)(void *, const char *), bool allow_loopback);
bool printer_queues_get(uint32_t id, airprint_queue_t *out);
int printer_queues_open(uint32_t id, const printer_driver_t *driver);
int printer_queues_open_wait(uint32_t id, const printer_driver_t *driver,
                             airprint_stop_fn stop, void *stop_ctx);
void printer_queues_list(airprint_http_t *h, const char *token);
// Sends the response, or returns a validation error for management to send.
const char *printer_queues_update(airprint_http_t *h, const char *body, size_t len, const char *token);
