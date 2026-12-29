// Included by cloud_control.c. Only the existing internal-stack worker runs
// TLS. A single bounded PSRAM slot is shared with the LAN settings handler.
// All state transitions hold settings_lock. Never hold it over a WAN request.
#ifdef PRINTSERVER_NO_USB
#define SUPPORT_CAP 2560
#else
#define SUPPORT_CAP 8192
#endif
typedef struct {
    char id[33], data[SUPPORT_CAP];
    enum { SUPPORT_WAIT, SUPPORT_WORK, SUPPORT_DONE } phase;
    bool invite, canceled;
    int64_t expires;
} support_slot_t;
static support_slot_t *support_slot;
static void support_clear(void) {
    if(!support_slot)return;
    if(support_slot->phase==SUPPORT_WORK){support_slot->canceled=true;return;}
    erase(support_slot,sizeof *support_slot);
    free(support_slot);
    support_slot=NULL;
}
static bool invite_allowed(void) {
    return atomic_load(&remote_enabled)&&!atomic_load(&usbip_mode)&&CLOUD_ALLOWS_TARGET();
}
static bool support_send(support_slot_t *s) {
    const char *path=s->invite?"invite":"feedback";
    esp_http_client_handle_t c=client(s->invite?HOST "/api/v1/control/invite":HOST "/api/v1/control/feedback");
    if(!c)return false;
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    int n=(int)strlen(s->data);
    bool ok=signed_json(c,path,s->data,n)&&esp_http_client_open(c,n)==ESP_OK&&esp_http_client_write(c,s->data,n)==n;
    int64_t size=ok?esp_http_client_fetch_headers(c):-1;
    ok=size>1&&size<SUPPORT_CAP&&esp_http_client_get_status_code(c)==200&&!esp_http_client_is_chunked_response(c);
    for(int pos=0;ok&&pos<size;){
        int got=esp_http_client_read(c,s->data+pos,(int)(size-pos));
        if(got<=0){ok=false;break;}
        pos+=got;
    }
    ok=ok&&esp_http_client_is_complete_data_received(c);
    if(ok)s->data[size]=0;
    esp_http_client_cleanup(c);
    return ok;
}
static void support_step(void) {
    if(xSemaphoreTake(settings_lock,0)!=pdTRUE)return;
    support_slot_t *s=support_slot;
    if(s&&s->expires<=esp_timer_get_time()){support_clear();s=NULL;}
    if(!s||s->phase!=SUPPORT_WAIT){xSemaphoreGive(settings_lock);return;}
    if(s->invite&&atomic_load(&sync_print_consent)){
        xSemaphoreGive(settings_lock);
        return;
    }
    s->phase=SUPPORT_WORK;
    bool run=enabled(0)&&atomic_load(&online)&&bound_id[0]&&!is_busy()&&!atomic_load(&cups_busy)&&
        (!s->invite||invite_allowed());
    polling=true;
    xSemaphoreGive(settings_lock);
    bool ok=false;
#if !defined(PRINTSERVER_QEMU_SELFTEST) || defined(PRINTSERVER_QEMU_CLOUD_TEST)
    ok=run&&support_send(s);
#else
    (void)run;(void)support_send;
#endif
    xSemaphoreTake(settings_lock,portMAX_DELAY);
    polling=false;
    s->phase=SUPPORT_DONE;
    if(s->canceled||!enabled(0)||s->expires<=esp_timer_get_time())support_clear();
    else if(!ok)strcpy(s->data,run?"{\"error\":\"unreachable\"}":"{\"error\":\"busy\"}");
    xSemaphoreGive(settings_lock);
}
static void reply(airprint_http_t *h,const char *status,const char *s);
static void support_local(airprint_http_t *h,const char *v) {
    if(LAN_TOKEN[0]&&!airprint_token_matches(LAN_TOKEN,airprint_http_auth_token(h))){
        reply(h,"403 Forbidden","{}");return;
    }
    if(support_slot&&support_slot->expires<=esp_timer_get_time())support_clear();
    support_slot_t *s=support_slot;
    if(!strncmp(v,"read:",5)){
        if(!s||s->canceled||strcmp(v+5,s->id)||!enabled(0)||(s->invite&&!invite_allowed())){
            reply(h,"200 OK","{\"error\":\"expired\"}");return;
        }
        if(s->phase!=SUPPORT_DONE){reply(h,"200 OK","{\"pending\":true}");return;}
        reply(h,"200 OK",s->data);
        support_clear();
        return;
    }
    bool invite=!strcmp(v,"invite");
    if(!invite&&(strncmp(v,"feedback:",9)||v[9]!='{'||strlen(v+9)>2048)){
        reply(h,"400 Bad Request","{}");return;
    }
    if(!enabled(0)||!atomic_load(&online)||!worker_handle||(invite&&!invite_allowed())){
        reply(h,"200 OK","{\"error\":\"offline\"}");return;
    }
    if(s||is_busy()||atomic_load(&cups_busy)){
        reply(h,"200 OK","{\"error\":\"busy\"}");return;
    }
    s=heap_caps_calloc(1,sizeof *s,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!s)s=calloc(1,sizeof *s);
    if(!s){reply(h,"503 Service Unavailable","{}");return;}
    uint8_t random[16];esp_fill_random(random,sizeof random);
    hex(s->id,random,sizeof random);
    s->expires=esp_timer_get_time()+25LL*1000000;
    s->invite=invite;
    if(invite)snprintf(s->data,sizeof s->data,"{\"op\":\"%s\",\"boot\":\"%s\",\"generation\":%u}",
        v,boot_id,(unsigned)cloud_target_generation());
    else strcpy(s->data,v+9);
    support_slot=s;
    char result[64];
    snprintf(result,sizeof result,"{\"request\":\"%s\"}",s->id);
    reply(h,"200 OK",result);
}
