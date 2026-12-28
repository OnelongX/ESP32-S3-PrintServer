// Included once by the internal-stack cloud worker. A signed request to
// start is the only transition that permits a first USB write.
typedef struct {
    unsigned generation;
    int64_t deadline;
    bool wrote, ipp;
} remote_transfer_t;

static bool remote_stop(void *ctx) {
    remote_transfer_t *t=ctx;
    return !atomic_load(&remote_enabled) || !enabled(0) || atomic_load(&usbip_mode) ||
        printer_target_is_net() || usb_printer_generation()!=t->generation ||
        web_ota_busy() || management_restarting() || esp_timer_get_time()>=t->deadline;
}

static int remote_write(void *ctx,const uint8_t *b,size_t n) {
    remote_transfer_t *t=ctx;
    if (remote_stop(t)) return -1;
    // Spooling is reversible. Only sync after every page has rendered.
    if (t->ipp) return usb_ipp_write(b,n);
    if (n) t->wrote=true;
    return cups_sink_write(b,n)==ESP_OK?0:-1;
}

static bool remote_request(const char *id, const char *op, uint8_t *out, size_t len, remote_transfer_t *t) {
    char body[176];
    int n=snprintf(body,sizeof body,"{\"id\":\"%s\",\"op\":\"%s\",\"boot\":\"%s\",\"generation\":%u}",
                   id,op,boot_id,t->generation);
    if(n<1 || n>=sizeof body || !enabled(0)) return false;
    esp_http_client_handle_t c=client(HOST "/api/v1/control/remote");
    if(!c)return false;
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    bool ok=signed_json(c,"remote",body,n)&&esp_http_client_open(c,n)==ESP_OK&&
        esp_http_client_write(c,body,n)==n&&esp_http_client_fetch_headers(c)==(int64_t)len&&
        esp_http_client_get_status_code(c)==200&&!esp_http_client_is_chunked_response(c);
    for(size_t pos=0;ok && pos<len;) {
        if(len>2 && remote_stop(t)) {ok=false;break;}
        size_t count=len-pos>4096?4096:len-pos;
        int got=esp_http_client_read(c,(char*)out+pos,count);
        if(got<=0){ok=false;break;}
        pos+=(size_t)got;
    }
    ok=ok&&esp_http_client_is_complete_data_received(c);
    esp_http_client_cleanup(c);
    return ok;
}

static void remote_print(const char *id,const char *sha,const char *bytes,const char *generation,const char *type) {
    uint8_t expected[32], actual[32],ack[2];
    if(!id||!uuid(id)||!sha||!unhex(sha,expected,32)||!bytes||strlen(bytes)>7||
       strspn(bytes,"0123456789")!=strlen(bytes)||!generation||!type||!atomic_load(&remote_enabled))return;
    size_t n=strtoul(bytes,NULL,10);
    remote_transfer_t t={.generation=usb_printer_generation(),.deadline=esp_timer_get_time()+75000000};
    char gen[12];
    snprintf(gen,sizeof gen,"%u",t.generation);
    if(strcmp(gen,generation)||remote_stop(&t)||is_busy())return;
    usb_printer_info_t info;
    if(!usb_printer_get_info(&info))return;
    const printer_driver_t *drv=print_job_match_usb(&info);
    const char *route=rp_route(drv,info.vid,info.pid,info.ipp_usb);
    if(!route||strcmp(type,route))return;
    t.ipp=info.ipp_usb;
    bool local=!strcmp(type,"mono");
    if(local?(!rp_supported(drv)||!rp_valid_size(n)):
        (strcmp(type,"cups")||drv||n<100||n>CUPS_RESULT_MAX))return;
    size_t cap=0;
    bool owns=false,ok=false;
    const char *status="failed";
    uint8_t *row=NULL,*payload=sbuf_acquire_sized(SBUF_PRINT,n,&cap);
    if(!payload||cap<n)goto cleanup;
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    if(local)row=malloc(RP_WIDTH);
#else
    if(local)row=heap_caps_malloc(RP_WIDTH,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#endif
    if((local&&!row)||!remote_request(id,"fetch",payload,n,&t)||
       !digest(payload,n,actual)||memcmp(expected,actual,32)||remote_stop(&t))goto cleanup;
    if(t.ipp) {
        if(usb_ipp_open(info.vid,info.pid,0,0,!info.ipp_usb_vendor)!=0)goto cleanup;
    } else if(cups_sink_begin(remote_stop,&t)!=ESP_OK)goto cleanup;
    owns=true;
    if(remote_stop(&t)||print_job_usb_driver()!=drv)goto cleanup;
    if(!remote_request(id,"start",ack,2,&t)||memcmp(ack,"OK",2)||remote_stop(&t))goto cleanup;
    t.deadline=esp_timer_get_time()+120000000;
    if(local) {
        printer_io_t io={.ctx=&t,.write=remote_write};
        ok=rp_render(drv,&io,payload,n,row,remote_stop)==0;
    } else {
        ok=true;
        for(size_t at=0;at<n;at+=4096) {
            size_t count=n-at>4096?4096:n-at;
            if(remote_write(&t,payload+at,count)<0){ok=false;break;}
        }
    }
    if(t.ipp) {
        if(ok&&!remote_stop(&t)) {
            t.wrote=true; // Transport failure may follow acceptance. Never replay automatically.
            ok=usb_ipp_sync()==0&&!remote_stop(&t);
        } else ok=false;
    } else ok=ok&&t.wrote&&!remote_stop(&t)&&cups_sink_flush()==ESP_OK&&!remote_stop(&t);
    status=ok?"sent":t.wrote?"uncertain":"failed";
cleanup:
    if(owns) {
        if(t.ipp)usb_ipp_close();
        else cups_sink_end(t.wrote&&!ok);
    }
    if(payload){erase(payload,cap);sbuf_release(SBUF_PRINT,0);}
    if(row){erase(row,RP_WIDTH);free(row);}
    // Lost acknowledgements become uncertain on the server, never a replay.
    if(!remote_request(id,status,ack,2,&t))ESP_LOGW("cloud","remote print receipt pending review");
}
