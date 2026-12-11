#pragma once
#include <stdbool.h>

// Recovery mode clears the settings that can brick a deployed device offline:
// Wi-Fi credentials, USB/IP mode, the cloud configuration and the driver
// profile/catalog. It never touches the OTA trust anchor or the bootloader.
//
// Triggered by holding the BOOT button at power-on, or automatically after
// three quick reboots (a crash loop). After clearing, the device restarts into
// the setup hotspot so it can be provisioned again.
bool recovery_boot(void);

// Call once the device has been healthy for a while; clears the crash counter.
void recovery_healthy(void);
// Local, CSRF-protected trigger from the device's own settings page.
void recovery_trigger(void);