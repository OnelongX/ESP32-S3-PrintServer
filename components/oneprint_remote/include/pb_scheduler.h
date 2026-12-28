// Minimal pb_scheduler.h shim for OnePrint Remote Print on ESP32-S3.
// Implemented in pb_remote_esp32_bridge.c using FreeRTOS mutexes + esp_timer.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PB_USB_SLOTS 4

typedef enum { PB_USB_NONE, PB_USB_RAW, PB_USB_LOCAL, PB_USB_IP } pb_usb_owner_t;
typedef bool (*pb_usb_cancel_fn)(void *ctx);

uint64_t pb_now_ms(void);
bool pb_slot_wait(unsigned slot, pb_usb_owner_t owner, unsigned timeout_ms,
                  pb_usb_cancel_fn cancelled, void *ctx);
void pb_slot_release(unsigned slot, pb_usb_owner_t owner);
