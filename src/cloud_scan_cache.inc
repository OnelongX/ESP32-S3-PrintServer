// Included by cloud_control.c. All calls hold settings_lock. Keep one
// short-lived copy in PSRAM, never persist the bearer QR or log poll bodies.
static struct {
    char request[33];
    int64_t request_until;
    char *json;
    uint32_t generation;
    unsigned revision;
    int64_t until;
} scan_cache;

static void scan_forget(void) {
    if(scan_cache.json) {
        erase(scan_cache.json,strlen(scan_cache.json));
        free(scan_cache.json);
    }
    memset(&scan_cache,0,sizeof scan_cache);
}

static unsigned scan_known(uint32_t generation) {
    if(scan_cache.generation!=generation||esp_timer_get_time()>=scan_cache.until)scan_forget();
    return scan_cache.revision;
}

// Only accept "qr1 REV" (renew matching lease) or "qr1 REV\nROW\nROW..."
// from an idle poll. Rebuild the LAN response using the local escaped model.
static bool scan_update(const char *part,uint32_t generation,const char *model) {
    if(!part||strncmp(part,"qr1 ",4))return false;
    const char *p=part+4;
    size_t digits=strspn(p,"0123456789");
    if(!digits||digits>9||*p=='0')return false;
    unsigned rev=(unsigned)strtoul(p,NULL,10);
    p+=digits;
    if(!*p) {
        if(rev!=scan_known(generation))return false;
    } else {
        if(*p++!='\n')return false;
        size_t width=strspn(p,"01");
        if(width<21||width>80||(width-21)%4||strlen(p)!=width*(width+1)-1)return false;
        for(size_t i=0;i<width;i++) {
            const char *r=p+i*(width+1);
            if(strspn(r,"01")!=width||(i+1<width&&r[width]!='\n'))return false;
        }
        size_t cap=width*(width+3)+strlen(model)+96;
        if(cap>8192)return false;
        scan_forget();
        char *json=heap_caps_malloc(cap,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!json)return false;
        char *out=json+snprintf(json,cap,"{\"permanent\":true,\"revision\":%u,\"model\":\"%s\",\"rows\":[",rev,model);
        for(size_t i=0;i<width;i++) {
            if(i)*out++=',';
            *out++='"';
            memcpy(out,p+i*(width+1),width);
            out+=width;
            *out++='"';
        }
        strcpy(out,"]}");
        scan_cache.json=json;
        scan_cache.generation=generation;
        scan_cache.revision=rev;
    }
    scan_cache.until=esp_timer_get_time()+60LL*1000000;
    return true;
}
