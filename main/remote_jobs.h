// OnePrint remote_print.inc protocol. Called only from the signing worker.
static bool remote_request(const char *id,const char *op,unsigned gen,uint8_t *out,size_t len){
    char body[176];
    int n=snprintf(body,sizeof body,"{\"id\":\"%s\",\"op\":\"%s\",\"boot\":\"%s\",\"generation\":%u}",
                   id,op,boot_id,gen);
    cloud_status_t d={0};
    // exchange requires an exact Content-Length for remote payloads and
    // appends a terminator in the extra byte, including for binary data.
    return n>0&&n<sizeof body&&exchange("remote",body,NULL,(char*)out,len+1,&d)==200;
}
static void remote_job(char *command,unsigned gen,unsigned rev,bool mono){
    char *save=NULL,*id=strtok_r(command," ",&save),*sha=strtok_r(NULL," ",&save);
    char *bytes=strtok_r(NULL," ",&save),*generation=strtok_r(NULL," ",&save),*type=strtok_r(NULL," ",&save);
    char current[12];
    snprintf(current,sizeof current,"%u",gen);
    uint8_t expected[32],actual[32],ack[3];
    if(!id||!uuid(id)||!sha||!unhex(sha,expected,32)||!bytes||strlen(bytes)>7||
       strspn(bytes,"0123456789")!=strlen(bytes)||!generation||strcmp(current,generation)||
       !type||strcmp(type,mono?"mono":"cups")||strtok_r(NULL," ",&save))return;
    size_t n=strtoul(bytes,NULL,10);
    if(mono?!rp_valid_size(n):(n<100||n>4194304))return;
    if(!remote_allowed(rev)||!eligible(gen))return;
    const char *status="failed";
    bool owns=!atomic_exchange(&working,true);
    if(owns&&maintenance_begin()){
        uint8_t *payload=heap_caps_malloc(n+1,MALLOC_CAP_SPIRAM);
        if(payload&&remote_request(id,"fetch",gen,payload,n)&&digest(payload,n,actual)&&
           !memcmp(expected,actual,32)&&remote_allowed(rev)&&eligible(gen)&&
           remote_request(id,"start",gen,ack,2)&&!memcmp(ack,"OK",2)&&
           remote_allowed(rev)&&eligible(gen)){
            unsigned ticket=submit_cloud(payload,n,gen,rev,mono);
            if(ticket){
                payload=NULL;
                status=wait_usb(ticket)?"sent":"uncertain";
            }
        }
        if(payload){erase(payload,n+1);free(payload);}
        maintenance_end();
    }
    // Never replay a job after USB admission, even if a receipt is lost.
    remote_request(id,status,gen,ack,2);
    if(owns)working=false;
}

static void remote_invite(httpd_req_t *r,unsigned gen,unsigned rev){
    char body[128];
    snprintf(body,sizeof body,"{\"op\":\"invite\",\"boot\":\"%s\",\"generation\":%u}",boot_id,gen);
    cloud_status_t d={0};
    const size_t cap=8192;
    char *data=heap_caps_malloc(cap,MALLOC_CAP_SPIRAM);
    const char *reply="{\"error\":\"not_ready\"}";
    if(data&&remote_allowed(rev)&&remote_online(gen)){
        int code=exchange("invite",body,NULL,data,cap,&d);
        if(code==404)reply="{\"error\":\"unsupported\"}";
        else if(code!=200)reply="{\"error\":\"cloud\"}";
        else if(remote_allowed(rev)&&remote_online(gen))reply=data;
    }
    // cups_http already set no-store and application/json before handing off.
    httpd_resp_sendstr(r,reply);
    if(data){erase(data,cap);free(data);}
}
