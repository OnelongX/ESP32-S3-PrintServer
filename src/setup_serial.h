#pragma once
#include "wifi_setup_form.h"
#define SETUP_JSON_SIZE 6144
void setup_serial_start(void);
int setup_scan(void);
bool setup_scan_status(char *json,size_t size);
int setup_connect(const wifi_setup_credentials_t *credentials);
int setup_result(char *json,size_t size);
