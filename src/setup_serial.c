// One request per line on the existing 115200 8N1 console. Never echo RX.
#include "setup_serial.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dispatch(const char *line)
{
    char *json=calloc(1,SETUP_JSON_SIZE);
    if (!json) {printf("\nONEPRINT 503 {\"state\":\"error\"}\n");return;}
    int code=400;
    const char prefix[]="POST /setup/connect ";
    if (!strcmp(line,"POST /setup/scan")) code=setup_scan();
    else if (!strcmp(line,"GET /setup/scan-status")) code=setup_scan_status(json,SETUP_JSON_SIZE)?200:503;
    else if (!strcmp(line,"GET /setup/result") || !strcmp(line,"HEAD /setup/result")) code=setup_result(json,SETUP_JSON_SIZE);
    else if (!strncmp(line,prefix,sizeof prefix-1)) {
        wifi_setup_credentials_t cfg={0};
        const char *form=line+sizeof prefix-1;
        if (setup_form(form,strlen(form),&cfg)) code=setup_connect(&cfg);
        wifi_setup_clear(&cfg,sizeof cfg);
    }
    if (!json[0] || code>=400)
        snprintf(json,SETUP_JSON_SIZE,"{\"state\":\"%s\"}",code==202||code==303?"pending":code==409?"busy":"error");
    printf("\nONEPRINT %d %s\n",code,json);
    free(json);
}
static void serial_task(void *arg)
{
    char line[512];
    size_t n=0;
    bool discard=false;
    for (;;) {
        unsigned char b;
        if (uart_read_bytes(UART_NUM_0,&b,1,pdMS_TO_TICKS(1500))!=1) {
            if (n) {wifi_setup_clear(line,sizeof line);n=0;}
            discard=false;
            continue;
        }
        if (b=='\n') {
            if (n && line[n-1]=='\r') --n;
            line[n]=0;
            if (discard) printf("\nONEPRINT 400 {\"state\":\"error\"}\n");
            else if (n) dispatch(line);
            wifi_setup_clear(line,sizeof line);
            discard=false;
            n=0;
        } else if (!b || n>=sizeof line-1) discard=true;
        else if (!discard) line[n++]=(char)b;
    }
}
void setup_serial_start(void)
{
    if (uart_driver_install(UART_NUM_0,2048,0,0,NULL,0)!=ESP_OK) {
        ESP_LOGW("setup","UART0 unavailable");
        return;
    }
    if (xTaskCreateWithCaps(serial_task,"com_setup",6144,NULL,2,NULL,
                            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)!=pdPASS) {
        uart_driver_delete(UART_NUM_0);
        ESP_LOGW("setup","serial task unavailable");
    }
}
