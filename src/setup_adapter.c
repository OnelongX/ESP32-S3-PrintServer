#include "setup_serial.h"
#include "wifi.h"
#include "airprint_esp.h"
#include <stdio.h>

int setup_scan(void)
{
    esp_err_t err=wifi_portal_request_scan(!wifi_setup_active());
    return err==ESP_OK?202:err==ESP_ERR_TIMEOUT?429:503;
}
bool setup_scan_status(char *json,size_t size)
{
    return wifi_portal_scan_json(json,size)>0;
}
int setup_connect(const wifi_setup_credentials_t *cfg)
{
    if (!wifi_setup_active()) return wifi_connected() && airprint_enter_setup() ? 202 : 409;
    return wifi_portal_submit_manual(cfg)?303:409;
}
int setup_result(char *json,size_t size)
{
    char ip[16]={0};
    // UART starts before the AP or saved station connection is ready.
    // Do not offer a connect form until the provisioning task can accept it.
    bool setup = wifi_setup_active();
    bool connecting = setup && wifi_portal_connecting();
    bool ready = !connecting && wifi_get_ip(ip, sizeof ip);
    bool pending = connecting || (!ready && !setup);
    const char *state = ready ? "online" : pending ? "pending" : wifi_portal_failed() ? "error" : "idle";
    snprintf(json,size,"{\"state\":\"%s\",\"ip\":\"%s\",\"setup\":%s}",state,ready?ip:"",setup?"true":"false");
    return pending?202:200;
}
