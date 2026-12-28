#pragma once
#include "esp_http_server.h"
static bool same_origin(httpd_req_t *r){
 char host[96],origin[112],expected[112];
 if(!httpd_req_get_hdr_value_len(r,"Origin"))return true;
 if(httpd_req_get_hdr_value_str(r,"Origin",origin,sizeof origin)!=ESP_OK||
    httpd_req_get_hdr_value_str(r,"Host",host,sizeof host)!=ESP_OK)return false;
 snprintf(expected,sizeof expected,"http://%s",host);
 return !strcasecmp(origin,expected);
}
