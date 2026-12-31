// Included once by the internal-stack cloud worker. A signed request to
// start is the only transition that permits a first USB write.
typedef struct {
    unsigned generation;
    int64_t deadline;
    bool wrote, ipp, ipp_dirty;
    unsigned ipp_exchanges;
    esp_http_client_handle_t cli;
    char id[37];
    char reason[32];
    int page_cur;
    int64_t last_progress_us;
} remote_transfer_t;

typedef struct {
    size_t output;
    char root[65];
    bool invalid;
} remote_fetch_hdr_t;

typedef struct {
    esp_http_client_handle_t cli;
    remote_transfer_t *t;
    psa_hash_operation_t *whole;
} remote_stream_ctx_t;

static bool remote_stop(void *ctx) {
    remote_transfer_t *t=ctx;
    return !atomic_load(&remote_enabled) || !enabled(0) || atomic_load(&usbip_mode) ||
        printer_target_is_net() || usb_printer_generation()!=t->generation ||
        web_ota_busy() || management_restarting() || esp_timer_get_time()>=t->deadline;
}

static int remote_write(void *ctx,const uint8_t *b,size_t n) {
    remote_transfer_t *t=ctx;
    if (remote_stop(t)) return -1;
    // Spooling is reversible on small IPP requests; once large chunked jobs spill
    // onto USB bulk OUT, mark wrote so failures become uncertain, never replayed.
    if (t->ipp) {
        int rc = usb_ipp_write(b,n);
        if (usb_ipp_wrote()) t->wrote=true;
        if (rc!=0) return -1;
        if (n) t->ipp_dirty=true;
        return 0;
    }
    if (n) t->wrote=true;
    return cups_sink_write(b,n)==ESP_OK?0:-1;
}

static int remote_sync(void *ctx,const char *what) {
    remote_transfer_t *t=ctx;
    if (remote_stop(t)) return -1;
    if (t->ipp) {
        if (!what) return 0; // Defer final commit sync until full stream authenticates.
        if (!t->ipp_dirty) return 0;
        t->ipp_dirty=false;
        if (strcmp(what,"IPP")!=0 || t->ipp_exchanges++>0) t->wrote=true;
        return usb_ipp_sync();
    }
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    return what ? 0 : (cups_sink_flush()==ESP_OK?0:-1);
#else
    return print_job_sync(what);
#endif
}

static int remote_read(void *ctx,uint8_t *buf,size_t cap,uint32_t timeout_ms) {
    remote_transfer_t *t=ctx;
    if (remote_stop(t)) return -1;
    if (t->ipp) return usb_ipp_read(buf,cap,timeout_ms);
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
    (void)buf;(void)cap;(void)timeout_ms;
    return -1;
#else
    return usb_printer_read(buf,cap,timeout_ms);
#endif
}

static void remote_close_client(remote_transfer_t *t) {
    if (t->cli) {
        esp_http_client_cleanup(t->cli);
        t->cli=NULL;
    }
}

static esp_err_t remote_fetch_header(esp_http_client_event_t *e) {
    if (e->event_id!=HTTP_EVENT_ON_HEADER) return ESP_OK;
    remote_fetch_hdr_t *h=e->user_data;
    const char *v=e->header_value;
    if (!strcasecmp(e->header_key,"X-OnePrint-Output-Length")) {
        if (h->output||!*v||*v=='0'||strlen(v)>8||strspn(v,"0123456789")!=strlen(v)) h->invalid=true;
        else h->output=strtoul(v,NULL,10);
    } else if (!strcasecmp(e->header_key,"X-OnePrint-Block-Root")) {
        if (h->root[0]||strlen(v)!=64) h->invalid=true;
        else memcpy(h->root,v,65);
    }
    return ESP_OK;
}

static int remote_stream_wire_read(void *ctx,uint8_t *dst,size_t len) {
    remote_stream_ctx_t *s=ctx;
    if (remote_stop(s->t)) return -1;
    int got=esp_http_client_read(s->cli,(char*)dst,(int)len);
    return got>0?got:-1;
}

static bool remote_stream_complete(void *ctx) {
    remote_stream_ctx_t *s=ctx;
    return esp_http_client_is_complete_data_received(s->cli);
}

static bool remote_stream_total_update(void *ctx,const uint8_t *data,size_t len) {
    remote_stream_ctx_t *s=ctx;
    return psa_hash_update(s->whole,data,len)==PSA_SUCCESS;
}

static bool remote_stream_total_finish(void *ctx,uint8_t out[32]) {
    remote_stream_ctx_t *s=ctx;
    size_t sz=0;
    return psa_hash_finish(s->whole,out,32,&sz)==PSA_SUCCESS && sz==32;
}

static void remote_io_note(void *ctx, const char *what, int cmd, int status) {
    (void)cmd; (void)status;
    remote_transfer_t *t = ctx;
    if (!t || !what || !*what || t->reason[0]) return;
    size_t j = 0;
    for (size_t i = 0; what[i] && j + 1 < sizeof t->reason; ++i) {
        unsigned char c = (unsigned char)what[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
            t->reason[j++] = (char)c;
        else if (c >= 'A' && c <= 'Z')
            t->reason[j++] = (char)(c + ('a' - 'A'));
        else if (c == ' ')
            t->reason[j++] = '-';
    }
    t->reason[j] = 0;
}

static void remote_on_page(void *ctx, int page) {
    remote_transfer_t *t = ctx;
    if (!t || page < 1) return;
    t->page_cur = page;
    int64_t now_us = esp_timer_get_time();
    t->deadline = now_us + 180000000LL;
    if (page <= 1 || !t->id[0] || !enabled(0) || now_us - t->last_progress_us < 2500000LL) return;
    t->last_progress_us = now_us;
    char body[224];
    int n = snprintf(body, sizeof body,
                     "{\"id\":\"%s\",\"op\":\"progress\",\"boot\":\"%s\",\"generation\":%u,\"page\":%d}",
                     t->id, boot_id, t->generation, page);
    if (n < 1 || n >= (int)sizeof body) return;
    esp_http_client_handle_t c = client_sized_keepalive(HOST "/api/v1/control/remote", 512, 1500, false);
    if (!c) return;
    esp_http_client_set_method(c, HTTP_METHOD_POST);
    if (signed_json(c, "remote", body, (size_t)n) &&
        esp_http_client_open(c, n) == ESP_OK &&
        esp_http_client_write(c, body, n) == n) {
        esp_http_client_fetch_headers(c);
    }
    esp_http_client_cleanup(c);
}

static bool remote_request(const char *id, const char *op, uint8_t *out, size_t len, remote_transfer_t *t) {
    char body[256];
    int n = snprintf(body, sizeof body, "{\"id\":\"%s\",\"op\":\"%s\",\"boot\":\"%s\",\"generation\":%u",
                     id, op, boot_id, t->generation);
    if (n < 1 || n >= (int)sizeof body || !enabled(0)) return false;
    bool is_final = !strcmp(op, "sent") || !strcmp(op, "failed") || !strcmp(op, "uncertain");
    if (is_final && t->page_cur > 0) {
        int extra = snprintf(body + n, sizeof body - (size_t)n, ",\"page\":%d", t->page_cur);
        if (extra < 1 || n + extra >= (int)sizeof body) return false;
        n += extra;
    }
    if (is_final && t->reason[0]) {
        int extra = snprintf(body + n, sizeof body - (size_t)n, ",\"reason\":\"%s\"", t->reason);
        if (extra < 1 || n + extra >= (int)sizeof body) return false;
        n += extra;
    }
    if (n + 2 > (int)sizeof body) return false;
    body[n++] = '}';
    body[n] = 0;
    // Reuse a single keep-alive TLS session across fetch/start/receipt; retry once if stale.
    for(int attempt=0; attempt<2; ++attempt) {
        bool reused=t->cli!=NULL;
        if(!t->cli) {
            t->cli=client_sized_keepalive(HOST "/api/v1/control/remote",1024,4000,true);
            if(!t->cli)return false;
        }
        esp_http_client_handle_t c=t->cli;
        if(reused)esp_http_client_clear_response_buffer(c);
        esp_http_client_set_method(c,HTTP_METHOD_POST);
        bool sent=signed_json(c,"remote",body,n)&&esp_http_client_open(c,n)==ESP_OK&&
            esp_http_client_write(c,body,n)==n;
        bool ok=sent&&esp_http_client_fetch_headers(c)==(int64_t)len&&
            esp_http_client_get_status_code(c)==200&&!esp_http_client_is_chunked_response(c);
        for(size_t pos=0;ok && pos<len;) {
            if(len>2 && remote_stop(t)) {ok=false;break;}
            size_t count=len-pos>4096?4096:len-pos;
            int got=esp_http_client_read(c,(char*)out+pos,count);
            if(got<=0){ok=false;break;}
            pos+=(size_t)got;
        }
        ok=ok&&esp_http_client_is_complete_data_received(c);
        if(ok)return true;
        remote_close_client(t);
        // Never retry a non-idempotent "start" after bytes were already written.
        if(!reused || (sent&&!strcmp(op,"start")) || (len>2 && remote_stop(t)))return false;
    }
    return false;
}

static bool remote_oneshot_start(const char *id,remote_transfer_t *t) {
    char body[176];
    uint8_t ack[2];
    int n=snprintf(body,sizeof body,"{\"id\":\"%s\",\"op\":\"start\",\"boot\":\"%s\",\"generation\":%u}",
                   id,boot_id,t->generation);
    if(n<1 || n>=sizeof body || !enabled(0)) return false;
    esp_http_client_handle_t c=client_sized_keepalive(HOST "/api/v1/control/remote",1024,4000,false);
    if(!c) return false;
    esp_http_client_set_method(c,HTTP_METHOD_POST);
    bool ok=signed_json(c,"remote",body,n)&&esp_http_client_open(c,n)==ESP_OK&&
        esp_http_client_write(c,body,n)==n&&esp_http_client_fetch_headers(c)==2&&
        esp_http_client_get_status_code(c)==200&&!esp_http_client_is_chunked_response(c)&&
        esp_http_client_read(c,(char*)ack,2)==2&&esp_http_client_is_complete_data_received(c)&&
        memcmp(ack,"OK",2)==0;
    esp_http_client_cleanup(c);
    return ok;
}

static void remote_print(const char *id,const char *sha,const char *bytes,const char *generation,const char *type) {
    uint8_t expected[32], actual[32], ack[2];
    if(!id||!uuid(id)||!sha||!unhex(sha,expected,32)||!bytes||strlen(bytes)>8||
       strspn(bytes,"0123456789")!=strlen(bytes)||!generation||!type||!atomic_load(&remote_enabled))return;
    size_t n=strtoul(bytes,NULL,10);
    remote_transfer_t t={.generation=usb_printer_generation(),.deadline=esp_timer_get_time()+75000000};
    snprintf(t.id, sizeof t.id, "%s", id);
    char gen[12];
    snprintf(gen,sizeof gen,"%u",t.generation);
    if(strcmp(gen,generation)||remote_stop(&t)||is_busy()||!printer_fw_ready_for_jobs())return;
    usb_printer_info_t info;
    if(!usb_printer_get_info(&info))return;
    const printer_driver_t *drv=print_job_match_usb(&info);
    const char *route=rp_route(drv,info.vid,info.pid,info.ipp_usb);
    bool raster=rp_is_raster_type(type);
    bool mono600=!strcmp(type,"mono600");
    bool mono=!strcmp(type,"mono");
    bool local=raster||mono600||mono;
    if(!route||(local?strcmp(route,"mono"):strcmp(type,route)))return;
    t.ipp=info.ipp_usb;
    if(raster) {
        if(!rp_supported(drv)||(rp_type_requires_color(type)&&!drv->color)||n<44||n>RP_RASTER_MAX_BYTES)return;
    } else if(mono600) {
        if(!rp_supported(drv)||n<RP600_HDR_BYTES+1||n>RP600_MAX_BYTES)return;
    } else if(mono) {
        if(!rp_supported(drv)||!rp_valid_size(n))return;
    } else if(strcmp(type,"cups")||drv||n<100||n>RP_RASTER_MAX_BYTES) {
        return;
    }
    size_t cap=0;
    size_t row_bytes=0;
    if(mono600) row_bytes=RP600_WIDTH;
    else if(mono) row_bytes=(!printer_driver_has_dpi(drv,300)&&printer_driver_has_dpi(drv,600))?RP600_WIDTH:RP_WIDTH;
    bool owns=false, ok=false, framed=false;
    const char *status="failed";
    uint8_t *row=NULL, *payload=NULL;
    esp_http_client_handle_t stream_cli=NULL;
    psa_hash_operation_t whole=PSA_HASH_OPERATION_INIT;
    rp_block_reader_t blk={0};
    remote_stream_ctx_t sctx={0};

    bool is_cups = !strcmp(type, "cups");
    if(raster || is_cups) {
        // Advertise sha256-32k-v1 streaming blocks; also accept unframed payloads <= 4 MiB.
        remote_fetch_hdr_t hdr={0};
        char fbody[176];
        int fn=snprintf(fbody,sizeof fbody,"{\"id\":\"%s\",\"op\":\"fetch\",\"boot\":\"%s\",\"generation\":%u}",
                        id,boot_id,t.generation);
        if(fn<1||fn>=(int)sizeof fbody)goto cleanup;
        const esp_http_client_config_t fcfg={
            .url=HOST "/api/v1/control/remote",.timeout_ms=15000,.buffer_size=1024,.buffer_size_tx=1024,
            .disable_auto_redirect=true,.keep_alive_enable=false,.crt_bundle_attach=esp_crt_bundle_attach,
            .event_handler=remote_fetch_header,.user_data=&hdr
        };
        stream_cli=esp_http_client_init(&fcfg);
        if(!stream_cli)goto cleanup;
        esp_http_client_set_method(stream_cli,HTTP_METHOD_POST);
        if(!signed_json(stream_cli,"remote",fbody,(size_t)fn)||
           esp_http_client_set_header(stream_cli,"X-OnePrint-Blocks","sha256-32k-v1")!=ESP_OK||
           esp_http_client_open(stream_cli,fn)!=ESP_OK||
           esp_http_client_write(stream_cli,fbody,fn)!=fn)goto cleanup;
        int64_t flen=esp_http_client_fetch_headers(stream_cli);
        if(esp_http_client_get_status_code(stream_cli)!=200||esp_http_client_is_chunked_response(stream_cli))goto cleanup;
        framed=hdr.output||hdr.root[0];
        if(framed) {
            uint8_t root_hash[32];
            if(hdr.invalid||hdr.output!=n||flen!=(int64_t)rp_framed_wire_size(n)||!unhex(hdr.root,root_hash,32))
                goto cleanup;
            size_t need=(n>RP_BLOCK_DATA_MAX?RP_BLOCK_DATA_MAX:n)+32u;
            payload=sbuf_acquire_sized(SBUF_PRINT,need,&cap);
            if(!payload||cap<need||psa_hash_setup(&whole,PSA_ALG_SHA_256)!=PSA_SUCCESS)goto cleanup;
            sctx=(remote_stream_ctx_t){.cli=stream_cli,.t=&t,.whole=&whole};
            blk=(rp_block_reader_t){
                .ctx=&sctx,.read_wire=remote_stream_wire_read,.is_complete=remote_stream_complete,
                .sha256=digest,.total_update=remote_stream_total_update,.total_finish=remote_stream_total_finish
            };
            if(!rp_block_init(&blk,payload,n,root_hash,expected)||
               (raster && !rp_raster_magic_ok(type,payload+32,blk.cur_len))||remote_stop(&t))goto cleanup;
            if(!blk.total_left) {
                esp_http_client_cleanup(stream_cli);
                stream_cli=NULL;
            }
        } else {
            if(n>CUPS_RESULT_MAX||flen!=(int64_t)n)goto cleanup;
            payload=sbuf_acquire_sized(SBUF_PRINT,n,&cap);
            if(!payload||cap<n)goto cleanup;
            for(size_t pos=0;pos<n;) {
                if(remote_stop(&t))goto cleanup;
                size_t count=n-pos>4096?4096:n-pos;
                int got=esp_http_client_read(stream_cli,(char*)payload+pos,(int)count);
                if(got<=0)goto cleanup;
                pos+=(size_t)got;
            }
            if(!esp_http_client_is_complete_data_received(stream_cli)||
               !digest(payload,n,actual)||memcmp(expected,actual,32)||
               (raster && !rp_raster_magic_ok(type,payload,n))||remote_stop(&t))goto cleanup;
            esp_http_client_cleanup(stream_cli);
            stream_cli=NULL;
        }
    } else {
        payload=sbuf_acquire_sized(SBUF_PRINT,n,&cap);
        if(!payload||cap<n)goto cleanup;
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
        if(row_bytes)row=malloc(row_bytes);
#else
        if(row_bytes)row=heap_caps_malloc(row_bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#endif
        if((row_bytes&&!row)||!remote_request(id,"fetch",payload,n,&t)||
           !digest(payload,n,actual)||memcmp(expected,actual,32)||remote_stop(&t))goto cleanup;
        uint16_t pack_dpi=0;
        if(mono600&&(!rp_mono_pack_parse(payload,n,NULL,NULL,&pack_dpi,NULL)||
                     (!printer_driver_has_dpi(drv,(int)pack_dpi)&&
                      !(pack_dpi==300&&printer_driver_has_dpi(drv,600)))))goto cleanup;
    }

    if(t.ipp) {
        if(usb_ipp_open(info.vid,info.pid,0,0,!info.ipp_usb_vendor)!=0)goto cleanup;
    } else {
        if(cups_sink_begin(remote_stop,&t)!=ESP_OK)goto cleanup;
#ifndef PRINTSERVER_QEMU_CLOUD_TEST
        print_job_reset_sync();
#endif
    }
    owns=true;
    if(remote_stop(&t)||print_job_usb_driver()!=drv||!printer_fw_ready_for_jobs())goto cleanup;
    if(stream_cli) {
        if(!remote_oneshot_start(id,&t)||remote_stop(&t))goto cleanup;
    } else {
        if(!remote_request(id,"start",ack,2,&t)||memcmp(ack,"OK",2)||remote_stop(&t))goto cleanup;
    }
    t.deadline=esp_timer_get_time()+((raster||is_cups)?180000000LL:120000000LL);
    if(local) {
        int want_sides = rp_type_sides(type);
        printer_io_t io={
            .ctx=&t,.write=remote_write,.sync=remote_sync,.read=remote_read,
            .stopped=remote_stop,.note=remote_io_note,
            .sides=(want_sides && printer_driver_duplex(drv, info.device_id)) ? want_sides : 0,
        };
        if(raster) {
            if (framed) {
                ok=rp_render_raster_ex(drv,&io,rp_block_read,&blk,rp_type_requires_color(type),remote_stop,remote_on_page,&t)==0;
            } else {
                rp_mem_cursor_t cur={.buf=payload,.len=n,.pos=0};
                ok=rp_raster_magic_ok(type,payload,n) &&
                   rp_render_raster_ex(drv,&io,rp_mem_read,&cur,rp_type_requires_color(type),remote_stop,remote_on_page,&t)==0;
            }
        } else if(mono600) {
            ok=rp_render_mono600(drv,&io,payload,n,row,remote_stop)==0;
        } else {
            ok=rp_render(drv,&io,payload,n,row,remote_stop)==0;
        }
    } else if (framed) {
        uint8_t *chunk = rp_alloc_psram(4096);
        if (!chunk) { ok = false; }
        else {
            ok = true;
            for (;;) {
                int got = rp_block_read(&blk, chunk, 4096);
                if (got < 0) { ok = false; break; }
                if (got == 0) break;
                if (remote_write(&t, chunk, (size_t)got) < 0) { ok = false; break; }
                t.deadline = esp_timer_get_time() + 180000000LL;
            }
            if (blk.failed) ok = false;
            erase(chunk, 4096);
            free(chunk);
        }
    } else {
        ok=true;
        for(size_t at=0;at<n;at+=4096) {
            size_t count=n-at>4096?4096:n-at;
            if(remote_write(&t,payload+at,count)<0){ok=false;break;}
        }
    }
    if(stream_cli) {
        esp_http_client_cleanup(stream_cli);
        stream_cli=NULL;
    }
    if(t.ipp) {
        if(ok&&!remote_stop(&t)) {
            if(t.ipp_dirty) {
                t.wrote=true; // Transport failure may follow acceptance. Never replay automatically.
                t.ipp_dirty=false;
                ok=usb_ipp_sync()==0&&!remote_stop(&t);
            }
        } else ok=false;
    } else ok=ok&&t.wrote&&!remote_stop(&t)&&cups_sink_flush()==ESP_OK&&!remote_stop(&t);
    status=ok?"sent":t.wrote?"uncertain":"failed";
cleanup:
    psa_hash_abort(&whole);
    if(stream_cli)esp_http_client_cleanup(stream_cli);
    if(owns) {
        if(t.ipp)usb_ipp_close();
        else cups_sink_end(t.wrote&&!ok);
    }
    if(payload){erase(payload,cap);sbuf_release(SBUF_PRINT,0);}
    if(row){erase(row,row_bytes);free(row);}
    // Lost acknowledgements become uncertain on the server, never a replay.
    if(!remote_request(id,status,ack,2,&t))ESP_LOGW("cloud","remote print receipt pending review");
    remote_close_client(&t);
}
