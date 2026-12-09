#pragma once
#include <stdbool.h>
#include "esp_err.h"

// All LAN entry points use this one credential store. Setup recovery may set
// the password only after explicit physical setup and hotspot authentication.
typedef enum { ADMIN_OPEN, ADMIN_LOCKED, ADMIN_ERROR } admin_state_t;
admin_state_t admin_init(void);
admin_state_t admin_state(void);
void admin_random(char *out, unsigned bytes);
bool admin_password_valid(const char *password);
esp_err_t admin_set_password(const char *password, const char *session);
// Call only for bounded, validated credential submissions. Globally throttled.
esp_err_t admin_login(const char *password, char session[65]);
bool admin_session_valid(const char *session);
void admin_logout(const char *session);
