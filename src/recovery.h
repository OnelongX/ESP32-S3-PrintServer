#pragma once
#include <stdbool.h>
#include <stdint.h>

// Recovery mode clears the settings that can brick a deployed device offline:
// Wi-Fi credentials, USB/IP mode, the cloud configuration and the driver
// profile/catalog. It never touches the OTA trust anchor or the bootloader.
//
// Triggered by holding the second button at power-on, by the local web page,
// or automatically after three quick reboots (a crash loop). After clearing,
// the device restarts into the setup hotspot so it can be provisioned again.
bool recovery_boot(void);

// Call once the device has been healthy for a while; clears the crash counter.
void recovery_healthy(void);

// Local, CSRF-protected trigger from the device's own settings page.
void recovery_trigger(void);

// Test hooks (QEMU self test). They perform the same NVS operations without
// restarting the device.
void recovery_clear_settings(void);
void recovery_clear_crash_count(void);
uint8_t recovery_note_boot(void);
bool recovery_due(uint8_t boots);