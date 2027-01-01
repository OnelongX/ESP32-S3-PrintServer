#include <pthread.h>
#include "esp_pthread.h"

// Included once by the internal-stack cloud worker. A signed request to
// start is the only transition that permits a first USB write.
typedef struct {
    unsigned generation;
    int64_t deadline;
    bool wrote, ipp, ipp_dirty;
    unsigned ipp_exchanges;
    esp_http_client_handle_t cli;
    webrtc_p2p_t *p2p;
    int64_t last_p2p_poll_us;
    char id[37];
    char reason[32];
    atomic_int page_cur;
    int page_total;
    int64_t last_progress_us;
} remote_transfer_t;

#define RP_LONG_JOB_WINDOW_US (600000000LL)
#define RP_SHORT_JOB_WINDOW_US (180000000LL)
#define RP_PROGRESS_INTERVAL_US (15000000LL)
#define RP_PDF_STACK_SIZE (64 * 1024)

typedef struct {
    size_t output;
    char root[65];
    uint16_t first_block;
    bool has_block_fmt;
    bool z1;
    bool invalid;
} remote_fetch_hdr_t;

typedef struct {
    esp_http_client_handle_t cli;
    remote_transfer_t *t;
    psa_hash_operation_t *whole;
} remote_stream_ctx_t;

static void remote_p2p_pump(remote_transfer_t *t) {
    if (!t || !t->p2p) return;
    int64_t now_us = esp_timer_get_time();
    if (now_us - t->last_p2p_poll_us >= 25000LL) {
        t->last_p2p_poll_us = now_us;
        webrtc_p2p_poll(t->p2p, 0);
    }
}

static bool remote_request(const char *id, const char *op, uint8_t *out, size_t len, remote_transfer_t *t);

static void remote_progress(remote_transfer_t *t, bool force) {
    if (!t || !t->id[0] || !enabled(0)) return;
    int64_t now_us = esp_timer_get_time();
    if (!force && now_us - t->last_progress_us < RP_PROGRESS_INTERVAL_US) return;
    t->last_progress_us = now_us;
    uint8_t ack[2];
    if (!remote_request(t->id, "progress", ack, sizeof ack, t) || memcmp(ack, "OK", 2))
        ESP_LOGW("cloud", "remote progress not acknowledged");
}

static bool remote_stop(void *ctx) {
    remote_transfer_t *t=ctx;
    return !atomic_load(&remote_enabled) || !enabled(0) || atomic_load(&usbip_mode) ||
        printer_target_is_net() || usb_printer_generation()!=t->generation ||
        web_ota_busy() || management_restarting() || esp_timer_get_time()>=t->deadline;
}

static int remote_write(void *ctx,const uint8_t *b,size_t n) {
    remote_transfer_t *t=ctx;
    remote_p2p_pump(t);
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
    remote_p2p_pump(t);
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
    } else if (!strcasecmp(e->header_key,"X-OnePrint-Block-Format")) {
        if (h->has_block_fmt) h->invalid=true;
        else if (!strcmp(v,"sha256-32k-z1")) { h->has_block_fmt=true; h->z1=true; }
        else if (!strcmp(v,"sha256-32k-v1")) h->has_block_fmt=true;
        else h->invalid=true;
    } else if (!strcasecmp(e->header_key,"X-OnePrint-First-Block")) {
        if (h->first_block||!*v||*v=='0'||strlen(v)>5||strspn(v,"0123456789")!=strlen(v)) h->invalid=true;
        else {
            unsigned long fw=strtoul(v,NULL,10);
            if (fw<37ul||fw>RP_BLOCK_Z1_WIRE_MAX) h->invalid=true;
            else h->first_block=(uint16_t)fw;
        }
    }
    return ESP_OK;
}

static int rp_pdf_page_begin(void *user, const pdf_page_raster_t *pg) {
    raster_page_t r={.page=pg->page,.width=pg->width,.height=pg->height,.dpi=pg->dpi,.bytes_pp=pg->bytes_pp};
    return rp_raster_page_begin(user, &r);
}
static int rp_pdf_line(void *user, int y, const uint8_t *px) {
    return rp_raster_line(user, y, px);
}
static int rp_pdf_page_end(void *user, const pdf_page_raster_t *pg) {
    raster_page_t r={.page=pg->page,.width=pg->width,.height=pg->height,.dpi=pg->dpi,.bytes_pp=pg->bytes_pp};
    return rp_raster_page_end(user, &r);
}
static int rp_pdf_tick(void *user) {
    rp_raster_pipe_t *p=(rp_raster_pipe_t *)user;
#ifdef ESP_PLATFORM
    vTaskDelay(1);
#endif
    return p->stop(p->io.ctx) ? 1 : 0;
}

static int rp_render_pdf_doc(const printer_driver_t *d, const printer_io_t *io, pdf_doc_t *doc,
                             bool (*stop)(void *), void (*on_page)(void *ctx, int page), void *page_ctx) {
    if (!rp_supported(d) || !io || !io->write || !doc || !stop || stop(io->ctx)) return -1;
    int pages = pdf_page_count(doc);
    if (pages < 1 || pages > RP_RASTER_MAX_PAGES) return -1;
    // Use the same preference as AirPrint and the workbench. This keeps the
    // default at 600 dpi while making the configured 300 dpi mode effective
    // for remote PDF jobs too.
    int dpi = printer_driver_default_dpi(d);
    if (d->color && dpi > 300) {
        if (d->id && !strcmp(d->id, "oki-hiperc")) dpi = 300;
        else if (printer_driver_has_dpi(d, 300)) dpi = 300;
    }
    rp_raster_pipe_t p = {
        .drv = d,
        .io = *io,
        .stop = stop,
        .on_page = on_page,
        .page_ctx = page_ctx,
    };
    const pdf_sink_t sink = {rp_pdf_page_begin, rp_pdf_line, rp_pdf_page_end, rp_pdf_tick};
    int st = PDF_OK;
    for (int i = 0; i < pages && st == PDF_OK; ++i) {
        atomic_store(&((remote_transfer_t *)io->ctx)->page_cur, i + 1);
        st = pdf_render_page(doc, i, dpi, d->color, &sink, &p);
    }
    bool render_ok = (st == PDF_OK && !p.cb_err && p.pages_done == pages);
    int end = p.drv_job ? d->job_end(p.drv_job) : -1;
    free(p.gray_row);
    return (render_ok && end == 0) ? 0 : -1;
}

static void remote_io_note(void *ctx, const char *what, int cmd, int status);

// FreeType alone can use >16 KiB on Xtensa. Both preflight parsing and
// rendering must stay off the internal cloud stack, including P2P jobs.
typedef struct {
    const uint8_t *data;
    size_t len;
    pdf_doc_t *doc;
    const printer_driver_t *drv;
    const printer_io_t *io;
    void (*on_page)(void *, int);
    void *page_ctx;
    SemaphoreHandle_t done;
    bool ok;
} rp_pdf_work_t;

static void *rp_pdf_worker(void *arg) {
    rp_pdf_work_t *w = arg;
    if (!w->io) {
        pdf_limits_t lim = {.max_memory = 3u * 1024u * 1024u, .max_pages = RP_RASTER_MAX_PAGES};
        w->ok = pdf_open(&w->doc, w->data, w->len, &lim) == PDF_OK && pdf_page_count(w->doc) > 0;
    } else {
        w->ok = rp_render_pdf_doc(w->drv, w->io, w->doc, w->io->stopped, w->on_page, w->page_ctx) == 0;
        ESP_LOGI("cloud", "PDF render ok=%d stack_free_min=%u", w->ok,
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    xSemaphoreGive(w->done);
    return NULL;
}

static bool rp_run_pdf(remote_transfer_t *t, rp_pdf_work_t *w) {
    pthread_attr_t attr;
    pthread_t th;
    int rc = -1;
    esp_pthread_cfg_t previous = esp_pthread_get_default_config();
    (void)esp_pthread_get_cfg(&previous);
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    cfg.stack_size = RP_PDF_STACK_SIZE;
    cfg.pin_to_core = 1;
    cfg.thread_name = "remote_pdf";
    cfg.inherit_cfg = false;
    w->done = xSemaphoreCreateBinary();
    if (w->done && pthread_attr_init(&attr) == 0) {
        if (pthread_attr_setstacksize(&attr, RP_PDF_STACK_SIZE) == 0 && esp_pthread_set_cfg(&cfg) == ESP_OK) {
            rc = pthread_create(&th, &attr, rp_pdf_worker, w);
            esp_pthread_set_cfg(&previous);
        }
        pthread_attr_destroy(&attr);
    }
    if (rc == 0) {
        // Only the cloud thread signs requests. The worker owns USB and
        // mutable rendering state until join. Only page_cur is shared.
        int reported = 0;
        while (xSemaphoreTake(w->done, pdMS_TO_TICKS(500)) != pdTRUE) {
            if (!w->io) continue;
            int page = atomic_load(&t->page_cur);
            if (page > 0) {
                remote_progress(t, page != reported);
                reported = page;
            }
        }
        pthread_join(th, NULL);
    } else {
        remote_io_note(t, "pdf-memory", 0, 0);
    }
    if (w->done) vSemaphoreDelete(w->done);
    return rc == 0 && w->ok;
}

static bool rp_open_pdf(remote_transfer_t *t, pdf_doc_t **doc, const uint8_t *data, size_t len) {
    rp_pdf_work_t w = {.data = data, .len = len};
    bool ok = rp_run_pdf(t, &w);
    *doc = w.doc;
    if (ok) t->page_total = pdf_page_count(w.doc);
    else remote_io_note(t, "pdf-unsupported", 0, 0);
    return ok;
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
    t->deadline = now_us + RP_LONG_JOB_WINDOW_US;
    if (!t->page_total) remote_progress(t, true);
}

static bool remote_request(const char *id, const char *op, uint8_t *out, size_t len, remote_transfer_t *t) {
    char body[256];
    int n = snprintf(body, sizeof body, "{\"id\":\"%s\",\"op\":\"%s\",\"boot\":\"%s\",\"generation\":%u",
                     id, op, boot_id, t->generation);
    if (n < 1 || n >= (int)sizeof body || !enabled(0)) return false;
    bool is_final = !strcmp(op, "sent") || !strcmp(op, "failed") || !strcmp(op, "uncertain");
    int page = atomic_load(&t->page_cur);
    if ((is_final || !strcmp(op, "progress")) && page > 0) {
        int extra = snprintf(body + n, sizeof body - (size_t)n, ",\"page\":%d,\"pages\":%d", page, t->page_total);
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
    ESP_LOGI("cloud", "remote begin id=%s type=%s bytes=%s", id ? id : "?", type ? type : "?", bytes ? bytes : "?");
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
    bool is_pdf=rp_is_pdf_type(type);
    bool mono600=!strcmp(type,"mono600");
    bool mono=!strcmp(type,"mono");
    bool local=raster||is_pdf||mono600||mono;
    if(!route||(local?strcmp(route,"mono"):strcmp(type,route))) {
        ESP_LOGW("cloud", "remote rejected route=%s type=%s local=%d driver=%s", route ? route : "none",
                 type ? type : "?", local, drv ? drv->id : "none");
        return;
    }
    t.ipp=info.ipp_usb;
    if(raster) {
        if(!rp_supported(drv)||(rp_type_requires_color(type)&&!drv->color)||n<44||n>RP_RASTER_MAX_BYTES)return;
    } else if(is_pdf) {
        if(!rp_supported(drv)||n<64||n>RP_PDF_MAX_BYTES)return;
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
    uint8_t *row=NULL, *payload=NULL, *zscratch=NULL;
    pdf_doc_t *pdf_doc=NULL;
    esp_http_client_handle_t stream_cli=NULL;
    psa_hash_operation_t whole=PSA_HASH_OPERATION_INIT;
    rp_block_reader_t blk={0};
    remote_stream_ctx_t sctx={0};

    bool is_cups = !strcmp(type, "cups");
    if(raster || is_pdf || is_cups) {
        // Advertise sha256-32k-z1 (lossless per-block raw DEFLATE) with v1 fallback.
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
           esp_http_client_set_header(stream_cli,"X-OnePrint-Blocks","sha256-32k-z1,sha256-32k-v1")!=ESP_OK||
           esp_http_client_open(stream_cli,fn)!=ESP_OK||
           esp_http_client_write(stream_cli,fbody,fn)!=fn)goto cleanup;
        int64_t flen=esp_http_client_fetch_headers(stream_cli);
        if(esp_http_client_get_status_code(stream_cli)!=200||esp_http_client_is_chunked_response(stream_cli))goto cleanup;
        const bool any_frame=hdr.output||hdr.root[0]||hdr.has_block_fmt||hdr.first_block;
        framed=hdr.output&&hdr.root[0]&&(hdr.z1?hdr.first_block>=37u:!hdr.first_block);
        if(hdr.invalid||(!framed&&any_frame))goto cleanup;
        if(framed) {
            uint8_t root_hash[32];
            bool wire_len_ok = hdr.z1
                ? (flen>=(int64_t)hdr.first_block && flen<=(int64_t)(n + 36u*((n+RP_BLOCK_DATA_MAX-1u)/RP_BLOCK_DATA_MAX)))
                : (flen==(int64_t)rp_framed_wire_size(n));
            if(hdr.output!=n||!wire_len_ok||!unhex(hdr.root,root_hash,32))
                goto cleanup;
            size_t spool_need = hdr.z1 ? RP_BLOCK_Z1_SPOOL_BYTES : ((n>RP_BLOCK_DATA_MAX?RP_BLOCK_DATA_MAX:n)+32u);
            uint8_t *blk_mem = NULL;
            if (is_pdf) {
                payload = sbuf_acquire_sized(SBUF_PRINT, n, &cap);
                zscratch = (uint8_t *)rp_alloc_psram(spool_need);
                blk_mem = zscratch;
                if (!payload || cap < n || !zscratch) goto cleanup;
            } else {
                payload = sbuf_acquire_sized(SBUF_PRINT, spool_need, &cap);
                blk_mem = payload;
                if (!payload || cap < spool_need) goto cleanup;
            }
            if(psa_hash_setup(&whole,PSA_ALG_SHA_256)!=PSA_SUCCESS)goto cleanup;
            sctx=(remote_stream_ctx_t){.cli=stream_cli,.t=&t,.whole=&whole};
            blk=(rp_block_reader_t){
                .ctx=&sctx,.read_wire=remote_stream_wire_read,.is_complete=remote_stream_complete,
                .sha256=digest,.total_update=remote_stream_total_update,.total_finish=remote_stream_total_finish
            };
            bool init_ok = hdr.z1
                ? rp_block_init_z1(&blk, blk_mem, n, hdr.first_block, root_hash, expected, pdf_inflate_raw_bound)
                : rp_block_init(&blk, blk_mem, n, root_hash, expected);
            if(!init_ok || remote_stop(&t)) goto cleanup;
            if(raster && !rp_raster_magic_ok(type, blk.plain_buf, blk.cur_len)) goto cleanup;
            if(is_pdf) {
                size_t got_total = 0;
                while(got_total < n) {
                    int got = rp_block_read(&blk, payload + got_total, n - got_total > 4096u ? 4096u : n - got_total);
                    if(got <= 0) goto cleanup;
                    got_total += (size_t)got;
                }
                if(blk.failed || got_total != n || memcmp(payload, "%PDF-", 5) != 0) goto cleanup;
                free(zscratch); zscratch = NULL;
                esp_http_client_cleanup(stream_cli); stream_cli = NULL;
            } else if(!blk.total_left) {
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
               (raster && !rp_raster_magic_ok(type,payload,n))||
               (is_pdf && memcmp(payload,"%PDF-",5)!=0)||remote_stop(&t))goto cleanup;
            esp_http_client_cleanup(stream_cli);
            stream_cli=NULL;
        }
        if(is_pdf) {
            // Pre-open PDF before claiming USB or sending "start", so unsupported
            // or encrypted PDFs fail cleanly with t.wrote == false.
            if (!rp_open_pdf(&t, &pdf_doc, payload, n)) goto cleanup;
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
    ESP_LOGI("cloud", "remote started id=%s driver=%s dpi=%d", id, drv ? drv->id : "cups", printer_preferred_dpi());
    t.deadline=esp_timer_get_time()+((raster||is_pdf||is_cups)?RP_LONG_JOB_WINDOW_US:RP_SHORT_JOB_WINDOW_US);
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
        } else if(is_pdf) {
            rp_pdf_work_t work = {.doc=pdf_doc, .drv=drv, .io=&io, .on_page=remote_on_page, .page_ctx=&t};
            ok=rp_run_pdf(&t, &work);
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
                t.deadline = esp_timer_get_time() + RP_LONG_JOB_WINDOW_US;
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
    if(pdf_doc)pdf_close(pdf_doc);
    if(zscratch)free(zscratch);
    psa_hash_abort(&whole);
    if(stream_cli)esp_http_client_cleanup(stream_cli);
    if(owns) {
        if(t.ipp)usb_ipp_close();
        else cups_sink_end(t.wrote&&!ok);
    }
    if(payload){erase(payload,cap);sbuf_release(SBUF_PRINT,0);}
    if(row){erase(row,row_bytes);free(row);}
    // Lost acknowledgements become uncertain on the server, never a replay.
    ESP_LOGI("cloud", "remote end id=%s status=%s page=%d wrote=%d", id, status, t.page_cur, t.wrote);
    if(!remote_request(id,status,ack,2,&t))ESP_LOGW("cloud","remote print receipt pending review");
    remote_close_client(&t);
}

// ===========================================================================
// WebRTC DataChannel P2P Print Session (0 cloud document bytes)

#define RP_P2P_MAX_BYTES (4u * 1024u * 1024u)

static void p2p_close_client(esp_http_client_handle_t *cli) {
    if (cli && *cli) {
        esp_http_client_cleanup(*cli);
        *cli = NULL;
    }
}

static bool p2p_http_post(esp_http_client_handle_t *cli, const char *op,
                          const char *body, size_t body_len,
                          char *out, size_t out_cap, size_t *out_len) {
    if (!enabled(0) || !cli) return false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool reused = (*cli != NULL);
        if (!*cli) {
            *cli = client_sized_keepalive(HOST "/api/v1/control/p2p", 1024, 4500, true);
            if (!*cli) return false;
        }
        esp_http_client_handle_t c = *cli;
        if (reused) esp_http_client_clear_response_buffer(c);
        esp_http_client_set_method(c, HTTP_METHOD_POST);
        bool sent = signed_json(c, "p2p", body, body_len) &&
                    esp_http_client_open(c, (int)body_len) == ESP_OK &&
                    esp_http_client_write(c, body, (int)body_len) == (int)body_len;
        int64_t rlen = sent ? esp_http_client_fetch_headers(c) : -1;
        bool ok = sent && esp_http_client_get_status_code(c) == 200 &&
                  !esp_http_client_is_chunked_response(c) && rlen >= 0;
        size_t got_total = 0;
        if (ok) {
            if (out && out_cap > 0) {
                if ((size_t)rlen >= out_cap) ok = false;
                while (ok && got_total < (size_t)rlen) {
                    int k = esp_http_client_read(c, out + got_total, (int)((size_t)rlen - got_total));
                    if (k <= 0) { ok = false; break; }
                    got_total += (size_t)k;
                }
                if (ok) out[got_total] = 0;
            } else if (rlen <= 256) {
                char drain[64];
                while (got_total < (size_t)rlen) {
                    size_t rem = (size_t)rlen - got_total;
                    int k = esp_http_client_read(c, drain, (int)(rem > sizeof drain ? sizeof drain : rem));
                    if (k <= 0) { ok = false; break; }
                    got_total += (size_t)k;
                }
            } else {
                ok = false;
            }
            ok = ok && esp_http_client_is_complete_data_received(c);
        }
        if (ok) {
            if (out_len) *out_len = got_total;
            return true;
        }
        p2p_close_client(cli);
        if (!reused || (sent && op && !strcmp(op, "start"))) return false;
    }
    return false;
}

typedef struct {
    remote_transfer_t *t;
    const printer_driver_t *drv;
    usb_printer_info_t info;
    const char *session;
    webrtc_p2p_t *p2p;
    uint8_t *payload;
    size_t cap;
    size_t expected_bytes;
    size_t got_bytes;
    uint8_t expected_sha[32];
    char type[16];
    bool begun;
    bool rx_done;
    bool sent_final;
    bool started_on_server;
    const char *status;
} p2p_job_ctx_t;

static bool p2p_stop(void *ctx) {
    return remote_stop(((p2p_job_ctx_t *)ctx)->t);
}

static bool p2p_render_stop(void *ctx) {
    remote_transfer_t *t = (remote_transfer_t *)ctx;
    remote_p2p_pump(t);
    return remote_stop(t);
}

static void p2p_flush_and_wait(webrtc_p2p_t *p, uint32_t max_ms) {
    if (!p) return;
    int64_t end_us = esp_timer_get_time() + (int64_t)max_ms * 1000LL;
    while (!webrtc_p2p_peer_closed(p)) {
        int64_t rem_ms = (end_us - esp_timer_get_time()) / 1000LL;
        if (rem_ms <= 0) break;
        webrtc_p2p_poll(p, rem_ms > 25 ? 25 : (uint32_t)rem_ms);
    }
}

static void p2p_on_page(void *ctx, int page) {
    p2p_job_ctx_t *jc = (p2p_job_ctx_t *)ctx;
    if (!jc || page < 1) return;
    jc->t->page_cur = page;
    jc->t->deadline = esp_timer_get_time() + RP_LONG_JOB_WINDOW_US;
    char msg[64];
    int n = snprintf(msg, sizeof msg, "{\"op\":\"progress\",\"page\":%d}", page);
    if (n > 0 && n < (int)sizeof msg) webrtc_p2p_send_text(jc->p2p, msg, (size_t)n);
    if (jc->p2p) webrtc_p2p_poll(jc->p2p, 0);
}

static bool p2p_parse_str_field(const char *json, const char *key, char *out, size_t cap) {
    char pat[32];
    int pn = snprintf(pat, sizeof pat, "\"%s\":\"", key);
    if (pn <= 0 || pn >= (int)sizeof pat) return false;
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += pn;
    const char *e = strchr(p, '"');
    if (!e || (size_t)(e - p) >= cap) return false;
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = 0;
    return true;
}

static void p2p_on_text(void *ctx, webrtc_p2p_t *p, const char *text, size_t len) {
    (void)len;
    p2p_job_ctx_t *jc = (p2p_job_ctx_t *)ctx;
    if (jc->begun || !strstr(text, "\"op\":\"begin\"")) return;
    char jid[40] = "", jtype[16] = "", jsha[68] = "";
    const char *bp = strstr(text, "\"bytes\":");
    if (!bp || !p2p_parse_str_field(text, "id", jid, sizeof jid) ||
        !p2p_parse_str_field(text, "type", jtype, sizeof jtype) ||
        !p2p_parse_str_field(text, "sha256", jsha, sizeof jsha) ||
        strcmp(jid, jc->t->id) != 0 || !unhex(jsha, jc->expected_sha, 32)) {
        const char *fb = "{\"op\":\"fallback\",\"reason\":\"invalid\"}";
        webrtc_p2p_send_text(p, fb, strlen(fb));
        jc->sent_final = true;
        webrtc_p2p_request_close(p);
        return;
    }
    size_t n = (size_t)strtoul(bp + 8, NULL, 10);
    bool raster = rp_is_raster_type(jtype);
    bool is_pdf = rp_is_pdf_type(jtype);
    bool mono600 = !strcmp(jtype, "mono600");
    bool mono = !strcmp(jtype, "mono");
    bool ok_type = (raster && (!rp_type_requires_color(jtype) || jc->drv->color) && n >= 44 && n <= RP_P2P_MAX_BYTES) ||
                   (is_pdf && n >= 64 && n <= RP_PDF_MAX_BYTES) ||
                   (mono600 && n >= RP600_HDR_BYTES + 1 && n <= RP_P2P_MAX_BYTES) ||
                   (mono && rp_valid_size(n) && n <= RP_P2P_MAX_BYTES);
    if (!ok_type) {
        const char *fb = "{\"op\":\"fallback\",\"reason\":\"size\"}";
        webrtc_p2p_send_text(p, fb, strlen(fb));
        jc->sent_final = true;
        webrtc_p2p_request_close(p);
        return;
    }
    jc->payload = sbuf_acquire_sized(SBUF_PRINT, n, &jc->cap);
    if (!jc->payload || jc->cap < n) {
        if (jc->payload) { sbuf_release(SBUF_PRINT, 0); jc->payload = NULL; }
        const char *fb = "{\"op\":\"fallback\",\"reason\":\"oom\"}";
        webrtc_p2p_send_text(p, fb, strlen(fb));
        jc->sent_final = true;
        webrtc_p2p_request_close(p);
        return;
    }
    snprintf(jc->type, sizeof jc->type, "%s", jtype);
    jc->expected_bytes = n;
    jc->got_bytes = 0;
    jc->begun = true;
    const char *ready = "{\"op\":\"ready\"}";
    webrtc_p2p_send_text(p, ready, strlen(ready));
}

static int p2p_on_binary(void *ctx, webrtc_p2p_t *p, const uint8_t *data, size_t len) {
    p2p_job_ctx_t *jc = (p2p_job_ctx_t *)ctx;
    if (!jc->begun || jc->rx_done || !jc->payload || jc->got_bytes + len > jc->expected_bytes) return -1;
    memcpy(jc->payload + jc->got_bytes, data, len);
    jc->got_bytes += len;
    if (jc->got_bytes == jc->expected_bytes) {
        // Return from the receive loop so sctp_handle_packet can transmit the
        // final SACK before mbedTLS / PDF / USB execution. Keep the DataChannel
        // alive for started, progress, done and the final cloud receipt.
        jc->rx_done = true;
        webrtc_p2p_request_handoff(p);
    }
    return 0;
}

static void p2p_execute_job(p2p_job_ctx_t *jc, esp_http_client_handle_t *sig_cli) {
    webrtc_p2p_t *p = jc->p2p;
    uint8_t actual[32];
    bool raster = rp_is_raster_type(jc->type);
    bool is_pdf = rp_is_pdf_type(jc->type);
    bool mono600 = !strcmp(jc->type, "mono600");
    bool ok = digest(jc->payload, jc->expected_bytes, actual) &&
              memcmp(actual, jc->expected_sha, 32) == 0 && !remote_stop(jc->t);
    if (ok && raster && !rp_raster_magic_ok(jc->type, jc->payload, jc->expected_bytes)) ok = false;
    if (ok && is_pdf && memcmp(jc->payload, "%PDF-", 5) != 0) ok = false;
    if (ok && mono600) {
        uint16_t pack_dpi = 0;
        if (!rp_mono_pack_parse(jc->payload, jc->expected_bytes, NULL, NULL, &pack_dpi, NULL) ||
            (!printer_driver_has_dpi(jc->drv, (int)pack_dpi) && !(pack_dpi == 300 && printer_driver_has_dpi(jc->drv, 600))))
            ok = false;
    }
    pdf_doc_t *pdf_doc = NULL;
    if (ok && is_pdf) {
        ok = rp_open_pdf(jc->t, &pdf_doc, jc->payload, jc->expected_bytes);
    }
    uint8_t *row = NULL;
    size_t row_bytes = 0;
    if (ok && (mono600 || !strcmp(jc->type, "mono"))) {
        row_bytes = mono600 ? RP600_WIDTH : ((!printer_driver_has_dpi(jc->drv, 300) && printer_driver_has_dpi(jc->drv, 600)) ? RP600_WIDTH : RP_WIDTH);
        row = (uint8_t *)rp_alloc_psram(row_bytes);
        if (!row) ok = false;
    }
    if (!ok) {
        if (pdf_doc) pdf_close(pdf_doc);
        if (row) free(row);
        const char *fb = "{\"op\":\"fallback\",\"reason\":\"verify\"}";
        webrtc_p2p_send_text(p, fb, strlen(fb));
        jc->sent_final = true;
        return;
    }

    // Acquire USB gate and notify server "start" BEFORE claiming commit to browser.
    // Any failure prior to "start" has 0 USB writes and cleanly triggers cloud fallback.
    bool owns = false;
    if (jc->t->ipp) {
        owns = (usb_ipp_open(jc->info.vid, jc->info.pid, 0, 0, !jc->info.ipp_usb_vendor) == 0);
    } else {
        owns = (cups_sink_begin(remote_stop, jc->t) == ESP_OK);
#ifndef PRINTSERVER_QEMU_CLOUD_TEST
        if (owns) print_job_reset_sync();
#endif
    }
    char sbody[256], ack[8] = "";
    int sn = snprintf(sbody, sizeof sbody,
                      "{\"op\":\"start\",\"session\":\"%s\",\"id\":\"%s\",\"boot\":\"%s\",\"generation\":%u,\"format\":\"%s\",\"bytes\":%u}",
                      jc->session, jc->t->id, boot_id, jc->t->generation, jc->type, (unsigned)jc->expected_bytes);
    bool start_ok = owns && !remote_stop(jc->t) && print_job_usb_driver() == jc->drv &&
                    printer_fw_ready_for_jobs() && sn > 0 && sn < (int)sizeof sbody &&
                    p2p_http_post(sig_cli, "start", sbody, (size_t)sn, ack, sizeof ack, NULL) &&
                    strcmp(ack, "OK") == 0;
    if (!start_ok) {
        if (owns) {
            if (jc->t->ipp) usb_ipp_close();
            else cups_sink_end(false);
        }
        if (pdf_doc) pdf_close(pdf_doc);
        if (row) { erase(row, row_bytes); free(row); }
        const char *fb = "{\"op\":\"fallback\",\"reason\":\"busy\"}";
        webrtc_p2p_send_text(p, fb, strlen(fb));
        jc->sent_final = true;
        return;
    }

    // Release signaling TLS session before rendering/USB streaming.
    p2p_close_client(sig_cli);
    jc->started_on_server = true;
    jc->t->deadline = esp_timer_get_time() + RP_LONG_JOB_WINDOW_US;
    jc->t->p2p = p;
    jc->t->last_p2p_poll_us = esp_timer_get_time();
    const char *started_msg = "{\"op\":\"started\"}";
    webrtc_p2p_send_text(p, started_msg, strlen(started_msg));
    webrtc_p2p_poll(p, 0);

    int want_sides = rp_type_sides(jc->type);
    printer_io_t io = {
        .ctx = jc->t, .write = remote_write, .sync = remote_sync, .read = remote_read,
        .stopped = p2p_render_stop, .note = remote_io_note,
        .sides = (want_sides && printer_driver_duplex(jc->drv, jc->info.device_id)) ? want_sides : 0,
    };
    if (is_pdf) {
        rp_pdf_work_t work = {.doc=pdf_doc, .drv=jc->drv, .io=&io, .on_page=p2p_on_page, .page_ctx=jc};
        ok = rp_run_pdf(jc->t, &work);
    } else if (raster) {
        rp_mem_cursor_t cur = {.buf = jc->payload, .len = jc->expected_bytes, .pos = 0};
        ok = rp_render_raster_ex(jc->drv, &io, rp_mem_read, &cur, rp_type_requires_color(jc->type), p2p_render_stop, p2p_on_page, jc) == 0;
    } else if (mono600) {
        ok = rp_render_mono600(jc->drv, &io, jc->payload, jc->expected_bytes, row, p2p_render_stop) == 0;
    } else {
        ok = rp_render(jc->drv, &io, jc->payload, jc->expected_bytes, row, p2p_render_stop) == 0;
    }
    if (jc->t->ipp) {
        if (ok && !remote_stop(jc->t)) {
            if (jc->t->ipp_dirty) {
                jc->t->wrote = true;
                jc->t->ipp_dirty = false;
                ok = usb_ipp_sync() == 0 && !remote_stop(jc->t);
            }
        } else ok = false;
    } else {
        ok = ok && jc->t->wrote && !remote_stop(jc->t) && cups_sink_flush() == ESP_OK && !remote_stop(jc->t);
    }
    jc->t->p2p = NULL;
    if (jc->t->ipp) usb_ipp_close();
    else cups_sink_end(jc->t->wrote && !ok);
    if (pdf_doc) pdf_close(pdf_doc);
    if (row) { erase(row, row_bytes); free(row); }

    jc->status = ok ? "sent" : jc->t->wrote ? "uncertain" : "failed";
    char done_msg[160];
    int dn = snprintf(done_msg, sizeof done_msg,
                      "{\"op\":\"done\",\"state\":\"%s\",\"page\":%d,\"reason\":\"%s\"}",
                      jc->status, jc->t->page_cur, jc->t->reason);
    if (dn > 0 && dn < (int)sizeof done_msg) webrtc_p2p_send_text(p, done_msg, (size_t)dn);
    jc->sent_final = true;
}

static void remote_p2p(const char *session, const char *id, const char *generation) {
    if (!session || !uuid(session) || !id || !uuid(id) || !generation || !atomic_load(&remote_enabled)) return;
    remote_transfer_t t = {.generation = usb_printer_generation(), .deadline = esp_timer_get_time() + 90000000LL};
    snprintf(t.id, sizeof t.id, "%s", id);
    char gen[12];
    snprintf(gen, sizeof gen, "%u", t.generation);
    if (strcmp(gen, generation) || remote_stop(&t) || is_busy() || !printer_fw_ready_for_jobs()) return;
    usb_printer_info_t info;
    if (!usb_printer_get_info(&info)) return;
    const printer_driver_t *drv = print_job_match_usb(&info);
    const char *route = rp_route(drv, info.vid, info.pid, info.ipp_usb);
    if (!route || strcmp(route, "mono") != 0 || !rp_supported(drv)) return;
    t.ipp = info.ipp_usb;

    char *offer_sdp = (char *)rp_alloc_psram(6145);
    char *answer_sdp = (char *)rp_alloc_psram(2048);
    char *ans_json = (char *)rp_alloc_psram(4608);
    esp_http_client_handle_t sig_cli = NULL;
    webrtc_p2p_t *p2p = NULL;
    p2p_job_ctx_t jc = {.t = &t, .drv = drv, .info = info, .session = session, .status = "failed"};
    if (!offer_sdp || !answer_sdp || !ans_json) goto cleanup;

    char req[224];
    int rn = snprintf(req, sizeof req, "{\"op\":\"accept\",\"session\":\"%s\",\"id\":\"%s\",\"boot\":\"%s\",\"generation\":%u}",
                      session, id, boot_id, t.generation);
    size_t offer_len = 0;
    if (rn < 1 || rn >= (int)sizeof req || !p2p_http_post(&sig_cli, "accept", req, (size_t)rn, offer_sdp, 6145, &offer_len) || offer_len < 32)
        goto cleanup;

    webrtc_p2p_cfg_t cfg = {
        .ctx = &jc,
        .on_text = p2p_on_text,
        .on_binary = p2p_on_binary,
        .stop = p2p_stop,
#ifdef PRINTSERVER_QEMU_CLOUD_TEST
        .disable_stun = true,
#else
        .disable_stun = false,
#endif
    };
    p2p = webrtc_p2p_create(&cfg, offer_sdp, answer_sdp, 2048);
    free(offer_sdp); offer_sdp = NULL;
    if (!p2p) goto cleanup;
    jc.p2p = p2p;

    // JSON-escape answer_sdp (including \r\n) and post back over the reused keep-alive TLS client
    int pos = snprintf(ans_json, 4608, "{\"op\":\"answer\",\"session\":\"%s\",\"id\":\"%s\",\"boot\":\"%s\",\"generation\":%u,\"sdp\":\"",
                       session, id, boot_id, t.generation);
    for (size_t i = 0; answer_sdp[i] && pos < 4580; ++i) {
        char c = answer_sdp[i];
        if (c == '\r') { ans_json[pos++] = '\\'; ans_json[pos++] = 'r'; }
        else if (c == '\n') { ans_json[pos++] = '\\'; ans_json[pos++] = 'n'; }
        else if (c == '"' || c == '\\') { ans_json[pos++] = '\\'; ans_json[pos++] = c; }
        else if ((unsigned char)c >= 0x20) ans_json[pos++] = c;
    }
    ans_json[pos++] = '"';
    ans_json[pos++] = '}';
    ans_json[pos] = 0;
    free(answer_sdp); answer_sdp = NULL;
    if (!p2p_http_post(&sig_cli, "answer", ans_json, (size_t)pos, NULL, 0, NULL)) goto cleanup;
    free(ans_json); ans_json = NULL;

    if (webrtc_p2p_run(p2p, 6500, 15000) == 0 && jc.rx_done) {
        p2p_execute_job(&jc, &sig_cli);
    }

cleanup:
    t.p2p = NULL;
    if (p2p) {
        if (jc.sent_final) p2p_flush_and_wait(p2p, 150);
        webrtc_p2p_destroy(p2p);
    }
    if (jc.payload) { erase(jc.payload, jc.cap); sbuf_release(SBUF_PRINT, 0); }
    free(offer_sdp);
    free(answer_sdp);
    free(ans_json);
    uint8_t ack[2];
    if (jc.started_on_server) {
        p2p_close_client(&sig_cli);
        if (!remote_request(id, jc.status, ack, 2, &t)) ESP_LOGW("cloud", "p2p receipt pending review");
        remote_close_client(&t);
    } else {
        char cbody[224];
        int cn = snprintf(cbody, sizeof cbody, "{\"op\":\"cancel\",\"session\":\"%s\",\"id\":\"%s\",\"boot\":\"%s\",\"generation\":%u}",
                          session, id, boot_id, t.generation);
        if (cn > 0 && cn < (int)sizeof cbody) p2p_http_post(&sig_cli, "cancel", cbody, (size_t)cn, NULL, 0, NULL);
        p2p_close_client(&sig_cli);
    }
}
