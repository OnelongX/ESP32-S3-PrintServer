// No proprietary firmware: synthetic transport/storage fixtures only.
#define PRINTER_FW_HOST_TEST
#include "../src/printer_fw_store.c"
#include <assert.h>
static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); } } while (0)
static unsigned char flash[0x80000], body[129143];
static esp_partition_t slot = {sizeof flash};
static usb_printer_info_t device;
static bool connected, busy, alloc_fail, read_fail, spawn_fail, corrupt_after_header;
static unsigned begin_calls, end_calls, header_writes;
static size_t last_write_offset;
static int64_t timer_step=1;
static void (*write_hook)(void), (*flush_hook)(void);
static size_t erase_calls, usb_bytes, write_calls;
static int64_t now;
static void (*worker)(void*);
static void (*begin_hook)(void), (*read_hook)(void);
static int write_fail_after = -1;
static unsigned digest_mode;
static unsigned cancel_calls;
static bool late_final_read, late_hash_finish;
static bool online, consent_saved, consent_fail, usb_maintenance, net_maintenance, gate_fail, net_gate_fail;
static unsigned fetch_calls;
static const char *fetch_error;
static void (*fetch_hook)(void);
bool printer_fw_auto_load(void) { return consent_saved; }
bool printer_fw_auto_save(bool enabled) { if(consent_fail)return false;consent_saved=enabled;return true; }
const char *printer_fw_source(uint16_t vid,uint16_t pid) { return printer_fw_profile(vid,pid)?"http://fixed-source/sihp.dl":NULL; }
const char *printer_fw_download(const printer_fw_profile_t*p,uint8_t*data,printer_fw_progress_t progress,void*arg) {
 fetch_calls++;CHECK(usb_maintenance && net_maintenance);CHECK(atomic_load(&s_owner)==PFW_FETCH);
 if(!progress(0,p->length,arg))return "download canceled";
 if(fetch_hook){void(*f)(void)=fetch_hook;fetch_hook=NULL;f();}
 if(!progress(p->length/2,p->length,arg))return "download canceled";
 if(fetch_error)return fetch_error;
 memset(data,0x5a,p->length);return progress(p->length,p->length,arg)?NULL:"download canceled";
}
static bool wifi_connected(void) { return online; }
static bool usb_printer_maintenance_begin(void) { if(gate_fail || usb_maintenance || busy)return false;usb_maintenance=true;return true; }
static void usb_printer_maintenance_end(void) { CHECK(usb_maintenance);usb_maintenance=false; }
static bool net_printer_maintenance_begin(void) { if(net_gate_fail || net_maintenance)return false;net_maintenance=true;return true; }
static void net_printer_maintenance_end(void) { CHECK(net_maintenance);net_maintenance=false; }
static void vTaskDelay(unsigned t) { (void)t; }

static void (*partition_hook)(void), (*flash_hook)(void);
static const char *auth_token=LAN_TOKEN;
static bool hook_header_only;
static int usb_write_result, usb_flush_result;
static const esp_partition_t *esp_partition_find_first(int a,int b,const char*c) { (void)a;(void)b;(void)c;return &slot; }
static int esp_partition_read(const esp_partition_t*p,size_t o,void*b,size_t n) { if(read_fail || o+n>p->size)return ESP_FAIL;memcpy(b,flash+o,n);if(partition_hook && o>=sizeof(pfw_header_t)){void(*f)(void)=partition_hook;partition_hook=NULL;f();}return 0; }
static int esp_partition_write(const esp_partition_t*p,size_t o,const void*b,size_t n) { write_calls++;last_write_offset=o;if(o==0)header_writes++;else CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);if(write_fail_after==0 || o+n>p->size)return ESP_FAIL;if(write_fail_after>0)write_fail_after--;memcpy(flash+o,b,n);if(o==0 && corrupt_after_header)flash[sizeof(pfw_header_t)+32]^=1;if(flash_hook && (!hook_header_only || o==0)){void(*f)(void)=flash_hook;flash_hook=NULL;f();}return 0; }
static int esp_partition_erase_range(const esp_partition_t*p,size_t o,size_t n) { CHECK(o+n<=p->size);erase_calls++;memset(flash+o,255,n);return 0; }
static int64_t esp_timer_get_time(void) { now+=timer_step;return now; }
static const char *esp_err_to_name(int e) { (void)e;return "synthetic error"; }
static bool usb_printer_get_info(usb_printer_info_t*out) { *out=device;return connected; }
static int usb_printer_raw_job_begin(uint32_t n) { (void)n;begin_calls++;CHECK(atomic_load(&s_owner)==PFW_USB);CHECK(!usb_maintenance && !net_maintenance);if(begin_hook)begin_hook();return busy?ESP_FAIL:ESP_OK; }
static void usb_printer_job_end(bool b) { (void)b;end_calls++; }
static int usb_printer_write(const uint8_t*b,size_t n) { (void)b;CHECK(atomic_load(&s_owner)==PFW_USB);usb_bytes+=n;if(write_hook){void(*f)(void)=write_hook;write_hook=NULL;f();}return usb_write_result; }
static void usb_printer_cancel(void) { cancel_calls++; }
static int usb_printer_flush(void) { if(flush_hook)flush_hook();return usb_flush_result; }
static bool usb_printer_job_active(void) { return busy; }
static bool net_printer_job_active(void) { return false; }
static bool scan_service_active(void) { return false; }
static bool web_ota_busy(void) { return false; }
static int xTaskCreatePinnedToCore(void(*f)(void*),const char*n,unsigned s,void*a,int p,void*h,int c) { (void)n;(void)s;(void)a;(void)p;(void)h;(void)c;if(spawn_fail)return 0;worker=f;return pdPASS; }
static void vTaskDelete(void*p) { (void)p; }
static void events_poke(void) {}
static size_t events_json_str(char*b,size_t p,size_t n,const char*s) { int k=snprintf(b+p,p<n?n-p:0,"\"%s\"",s);return p+(size_t)k; }
static bool airprint_token_matches(const char*a,const char*b) { return b && !strcmp(a,b); }
static const char *airprint_http_auth_token(airprint_http_t*h) { (void)h;return auth_token; }
static void airprint_http_send_ex(airprint_http_t*h,const char*s,const char*t,const char*x,const void*b,size_t n) { (void)t;(void)x;snprintf(h->status,sizeof h->status,"%s",s);snprintf(h->response,sizeof h->response,"%.*s",(int)n,(const char*)b); }
static int64_t airprint_http_body_length(airprint_http_t*h) { return h->length; }
static int airprint_http_read_some(airprint_http_t*h,void*b,size_t n) { if(read_hook){void(*f)(void)=read_hook;read_hook=NULL;f();} if(read_fail)return -1;if(n>(size_t)h->length-h->pos)n=(size_t)h->length-h->pos;memcpy(b,h->body+h->pos,n);h->pos+=n;if(late_final_read && h->pos==(size_t)h->length)now+=PFW_UPLOAD_TIMEOUT_US;return (int)n; }
static void *heap_caps_malloc(size_t n,unsigned f) { (void)f;return alloc_fail?NULL:malloc(n); }
static int mbedtls_sha256_starts(mbedtls_sha256_context*c,int b) { (void)b;return digest_mode==2?-1:(SHA256_Init(c)?0:-1); }
static int mbedtls_sha256_update(mbedtls_sha256_context*c,const unsigned char*b,size_t n) { return digest_mode==3?-1:(SHA256_Update(c,b,n)?0:-1); }
static int mbedtls_sha256_finish(mbedtls_sha256_context*c,unsigned char*out) { if(late_hash_finish)now+=PFW_UPLOAD_TIMEOUT_US;if(digest_mode==4)return -1;int ok=SHA256_Final(out,c)?0:-1;if(ok==0 && digest_mode==1)memcpy(out,printer_fw_profile(0x03f0,0x4117)->sha256,32);return ok; }

static void reset(void) {
 online=consent_saved=consent_fail=usb_maintenance=net_maintenance=gate_fail=net_gate_fail=false;
 fetch_calls=0;fetch_error=NULL;fetch_hook=NULL;atomic_store(&s_auto_enabled,false);
 s_auto_attempts=0;s_next_attempt_us=0;s_download_received=s_download_total=0;
 snprintf(s_download_state,sizeof s_download_state,"idle");s_download_error[0]=0;
 memset(flash,255,sizeof flash);memset(body,0x5a,sizeof body);memset(&device,0,sizeof device);
 connected=busy=alloc_fail=read_fail=spawn_fail=corrupt_after_header=false;
 erase_calls=usb_bytes=write_calls=begin_calls=end_calls=header_writes=0;last_write_offset=999;
 write_fail_after=-1;worker=NULL;begin_hook=read_hook=write_hook=flush_hook=NULL;digest_mode=0;
 late_final_read=late_hash_finish=false;cancel_calls=0;partition_hook=flash_hook=NULL;hook_header_only=false;auth_token=LAN_TOKEN;atomic_flag_clear(&s_consent_owner);usb_write_result=usb_flush_result=0;now=0;timer_step=1;atomic_store(&s_owner,PFW_IDLE);printer_fw_on_disconnect();set_upload_state("idle","");
}
static airprint_http_t post(const char*path) { airprint_http_t h={.body=body,.length=sizeof body};CHECK(printer_fw_http(&h,"POST",path));return h; }
static airprint_http_t request(const char*method) { airprint_http_t h={0};CHECK(printer_fw_http(&h,method,"/api/printer-fw"));return h; }
static void seed(uint16_t pid) {
 pfw_header_t hdr={.magic=PFW_MAGIC,.vid=0x03f0,.pid=pid,.length=sizeof body};
 hdr.crc32=crc32_update(0,body,sizeof body);memcpy(flash,&hdr,sizeof hdr);memcpy(flash+sizeof hdr,body,sizeof body);
}
static void attach(void) { connected=true;device.vid=0x03f0;device.pid=0x4117; }
static void detach_reattach(void) { printer_fw_on_disconnect();connected=true; }
static void install_partition_detach(void) { partition_hook=detach_reattach; }
static void replace_model(void) { printer_fw_on_disconnect();device.pid=0x2b17; }
static void identity_only_change(void) { device.pid=0x2b17; }
static void run_worker(void) { CHECK(worker!=NULL);if(worker){void(*f)(void*)=worker;worker=NULL;f(NULL);}CHECK(atomic_load(&s_owner)==PFW_IDLE); }
static void attempt_overlap(void) {
 size_t before=erase_calls;airprint_http_t d=request("DELETE");CHECK(!strcmp(d.status,"409 Conflict"));
 airprint_http_t h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"409 Conflict"));
 printer_fw_maybe_upload_async(&device);CHECK(erase_calls==before);
}
static void policy_tests(void) {
 uint16_t pid=0;
 const char *bad[]={"", "?pid=", "?pid=0", "?pid=0000", "?pid=14117", "?pid=0x4117", "?pid=4117x", "?pid=+4117", "?pid=-4117", "?pid=4117%00", "?pid=4117%", "?pid=4117%ZZ", "?pid=4817", "?pid=4917", "?pid=0517", "?pid=4117&pid=4117", "?pid=4117&%70id=2b17", "?pid=4117&pid", "?pid=4117&pid="};
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++)CHECK(!printer_fw_parse_pid(bad[i],&pid));
 CHECK(printer_fw_parse_pid("?pid=%34%31%31%37",&pid) && pid==0x4117);
 CHECK(printer_fw_parse_pid("?name=a%2B.dl&pid=2B17",&pid) && pid==0x2b17);
 CHECK(!printer_fw_parse_pid("?pid=4117",NULL));
 CHECK(!printer_fw_profile(0x04a9,0x4117));CHECK(!printer_fw_profile(0x03f0,0));
 const printer_fw_profile_t *a=printer_fw_profile(0x03f0,0x4117),*b=printer_fw_profile(0x03f0,0x2b17);
 CHECK(a && b);CHECK(!printer_fw_payload_error(0x03f0,a->pid,a->length,a->sha256));
 CHECK(!printer_fw_payload_error(0x03f0,b->pid,b->length,b->sha256));
 CHECK(printer_fw_payload_error(0x03f0,0,a->length,a->sha256));
 CHECK(printer_fw_payload_error(0x03f0,0x4817,a->length,a->sha256));
 CHECK(printer_fw_payload_error(0x03f0,a->pid,b->length,a->sha256));
 CHECK(printer_fw_payload_error(0x03f0,a->pid,a->length,b->sha256));
 uint8_t changed[32];memcpy(changed,a->sha256,32);changed[31]^=1;
 CHECK(printer_fw_payload_error(0x03f0,a->pid,a->length,changed));
 char out[8];CHECK(printer_fw_query("?name=12345678","name",out,sizeof out)==-1);
 CHECK(printer_fw_query("?name=one&name=two","name",out,sizeof out)==-1);
 CHECK(printer_fw_query("?name=%00","name",out,sizeof out)==-1);
}
static void digest_tests(void) {
 static const uint8_t expected[32]={0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
 mbedtls_sha256_context c;uint8_t out[32];mbedtls_sha256_init(&c);CHECK(!mbedtls_sha256_starts(&c,0));CHECK(!mbedtls_sha256_update(&c,(const uint8_t*)"a",1));CHECK(!mbedtls_sha256_update(&c,(const uint8_t*)"bc",2));CHECK(!mbedtls_sha256_finish(&c,out));CHECK(!memcmp(expected,out,32));mbedtls_sha256_free(&c);
 CHECK(crc32_update(0,(const uint8_t*)"123456789",9)==0xcbf43926);
}
static void http_tests(void) {
 static unsigned char previous[sizeof flash];
 const char *bad[]={"?name=fixture.dl","?pid=0","?pid=14117","?pid=4117junk","?pid=4117&pid=2b17","?pid=4817","?pid=4117&name=%00","?pid=4117&name=one&name=two"};
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++){
  reset();seed(0);memcpy(previous,flash,sizeof flash);char path[128];snprintf(path,sizeof path,"/api/printer-fw%s",bad[i]);airprint_http_t h=post(path);
  CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(erase_calls==0);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(atomic_load(&s_owner)==PFW_IDLE);
 }
 reset();seed(0);memcpy(previous,flash,sizeof flash);airprint_http_t h=post("/api/printer-fw?pid=4117&name=sihp1018.dl");
 CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(erase_calls==0);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(worker==NULL);
 for(unsigned mode=0;mode<6;mode++){
  reset();seed(0);memcpy(previous,flash,sizeof flash);
  if(mode==0)alloc_fail=true;else if(mode==1)read_fail=true;else if(mode>=2 && mode<=4)digest_mode=mode;else timer_step=PFW_UPLOAD_TIMEOUT_US;
  h=post("/api/printer-fw?pid=4117");CHECK(strcmp(h.status,"200 OK"));CHECK(erase_calls==0);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(atomic_load(&s_owner)==PFW_IDLE);
 }
 reset();h=(airprint_http_t){.body=body,.length=1024};CHECK(printer_fw_http(&h,"POST","/api/printer-fw?pid=4117"));CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(!erase_calls);
 // Synthetic acceptance only: digest adapter substitutes a policy hash, never vendor bytes.
 reset();digest_mode=1;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"200 OK"));CHECK(erase_calls==1);CHECK(last_write_offset==0);CHECK(header_writes==1);CHECK(((pfw_header_t*)flash)->pid==0x4117);CHECK(strstr(h.response,"\"eligible\":true"));
 reset();digest_mode=1;write_fail_after=0;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);CHECK(atomic_load(&s_owner)==PFW_IDLE);
 reset();digest_mode=1;write_fail_after=32;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);
 reset();digest_mode=1;corrupt_after_header=true;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);
 reset();seed(0);h=request("GET");CHECK(strstr(h.response,"\"stored\":true"));CHECK(strstr(h.response,"\"eligible\":false"));CHECK(strstr(h.response,"legacy wildcard"));CHECK(!erase_calls);
 reset();seed(0x4117);h=request("HEAD");CHECK(strstr(h.response,"SHA-256 not reviewed"));
 reset();digest_mode=1;attach();read_hook=attempt_overlap;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"200 OK"));CHECK(worker!=NULL);run_worker();CHECK(usb_bytes==sizeof body);
}
static void probe_manual_gates(void) {
 CHECK(usb_maintenance && net_maintenance);
 bool usb=usb_printer_maintenance_begin(),net=net_printer_maintenance_begin();
 CHECK(!usb && !net);
 if(net)net_printer_maintenance_end();
 if(usb)usb_printer_maintenance_end();
}
static void manual_safety_tests(void) {
 static unsigned char previous[sizeof flash];airprint_http_t h;
 reset();digest_mode=1;attach();read_hook=probe_manual_gates;flash_hook=probe_manual_gates;
 h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"200 OK"));
 CHECK(!usb_maintenance && !net_maintenance);CHECK(worker);run_worker();CHECK(usb_bytes==sizeof body);
 // Admission failures must roll back only gates acquired by this request.
 for(unsigned i=0;i<4;i++) {
  reset();seed(0);memcpy(previous,flash,sizeof flash);digest_mode=1;
  if(i==0)gate_fail=true;
  if(i==1)net_gate_fail=true;
  if(i==2)usb_maintenance=true;
  if(i==3)net_maintenance=true;
  h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"409 Conflict"));
  CHECK(!erase_calls);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(atomic_load(&s_owner)==PFW_IDLE);
  CHECK(usb_maintenance==(i==2));CHECK(net_maintenance==(i==3));
 }
 // Every post-admission error releases both gates and the slot owner.
 for(unsigned i=0;i<10;i++) {
  reset();seed(0);memcpy(previous,flash,sizeof flash);digest_mode=1;
  if(i==0)alloc_fail=true;
  if(i==1)read_fail=true;
  if(i>=2 && i<=4)digest_mode=i;
  if(i==5)digest_mode=0;
  if(i==6)timer_step=PFW_UPLOAD_TIMEOUT_US;
  if(i==7)write_fail_after=0;
  if(i==8)write_fail_after=32;
  if(i==9)corrupt_after_header=true;
  h=post("/api/printer-fw?pid=4117");CHECK(strcmp(h.status,"200 OK"));
  CHECK(!usb_maintenance && !net_maintenance);CHECK(atomic_load(&s_owner)==PFW_IDLE);
  if(i<7){CHECK(!erase_calls);CHECK(!memcmp(previous,flash,sizeof flash));}
 }
 reset();h=(airprint_http_t){.body=body,.length=1024};CHECK(printer_fw_http(&h,"POST","/api/printer-fw?pid=4117"));
 CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(!usb_maintenance && !net_maintenance);
 // A complete last read or hash finalization can still finish too late.
 for(unsigned i=0;i<2;i++) {
  reset();seed(0);memcpy(previous,flash,sizeof flash);digest_mode=1;
  late_final_read=i==0;late_hash_finish=i==1;
  h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"408 Request Timeout"));
  CHECK(strstr(h.response,"upload timed out"));CHECK(!erase_calls);CHECK(!memcmp(previous,flash,sizeof flash));
  CHECK(!usb_maintenance && !net_maintenance);CHECK(atomic_load(&s_owner)==PFW_IDLE);CHECK(!worker);
 }
}
static void usb_tests(void) {
 reset();seed(0);attach();printer_fw_maybe_upload_async(&device);CHECK(!worker);CHECK(!usb_bytes);
 reset();seed(0x4117);attach();printer_fw_maybe_upload_async(&device);CHECK(!worker);CHECK(!usb_bytes);
 reset();digest_mode=1;seed(0x4117);attach();printer_fw_maybe_upload_async(&device);CHECK(worker);attempt_overlap();run_worker();CHECK(usb_bytes==sizeof body);CHECK(begin_calls==1 && end_calls==1);CHECK(!strcmp(s_last_upload,"ok"));CHECK(!printer_fw_needs_upload(device.vid,device.pid,device.device_id));
 reset();digest_mode=1;seed(0x4117);attach();spawn_fail=true;printer_fw_maybe_upload_async(&device);CHECK(!worker);CHECK(atomic_load(&s_owner)==PFW_IDLE);
 void (*hooks[])(void)={detach_reattach,replace_model,identity_only_change,attempt_overlap};
 for(size_t i=0;i<sizeof hooks/sizeof hooks[0];i++){
  reset();digest_mode=1;seed(0x4117);attach();begin_hook=hooks[i];printer_fw_maybe_upload_async(&device);run_worker();CHECK(end_calls==1);
  if(i==3){CHECK(usb_bytes==sizeof body);CHECK(!strcmp(s_last_upload,"ok"));}else{CHECK(!usb_bytes);CHECK(!strcmp(s_last_upload,"failed"));CHECK(!s_uploaded_pid);}
 }
 reset();digest_mode=1;seed(0x4117);attach();printer_fw_maybe_upload_async(&device);detach_reattach();run_worker();CHECK(!begin_calls);CHECK(!usb_bytes);
 reset();digest_mode=1;seed(0x4117);attach();write_hook=detach_reattach;printer_fw_maybe_upload_async(&device);run_worker();CHECK(usb_bytes==PFW_SECTOR_SIZE);CHECK(!s_uploaded_pid);CHECK(!strcmp(s_last_upload,"failed"));
 reset();digest_mode=1;seed(0x4117);attach();flush_hook=detach_reattach;printer_fw_maybe_upload_async(&device);run_worker();CHECK(!s_uploaded_pid);CHECK(!strcmp(s_last_upload,"failed"));
 reset();digest_mode=1;seed(0x4117);attach();flush_hook=identity_only_change;printer_fw_maybe_upload_async(&device);run_worker();CHECK(!s_uploaded_pid);CHECK(!strcmp(s_last_upload,"failed"));
 reset();digest_mode=1;seed(0x4117);attach();strcpy(device.device_id,"MFG:HP;FWVER:1;");printer_fw_maybe_upload_async(&device);CHECK(!worker);
 // A detach while the slot read is in progress must be checked before the write.
 reset();digest_mode=1;seed(0x4117);attach();printer_fw_maybe_upload_async(&device);begin_hook=NULL;partition_hook=NULL;
 // Install the read hook only after the worker has validated the stored payload.
 begin_hook=install_partition_detach;run_worker();CHECK(!usb_bytes);CHECK(cancel_calls==1);
 reset();digest_mode=1;seed(0x4117);attach();usb_write_result=ESP_FAIL;printer_fw_maybe_upload_async(&device);run_worker();CHECK(cancel_calls==1);CHECK(end_calls==1);CHECK(!s_uploaded_pid);
 reset();digest_mode=1;seed(0x4117);attach();usb_flush_result=ESP_FAIL;printer_fw_maybe_upload_async(&device);run_worker();CHECK(cancel_calls==1);CHECK(!s_uploaded_pid);
 reset();CHECK(!printer_fw_needs_upload(0x04a9,0x4117,""));CHECK(printer_fw_needs_upload(0x03f0,0x4817,""));
}
static airprint_http_t control(const char *path) { airprint_http_t h={0};CHECK(printer_fw_http(&h,"POST",path));return h; }
static void enable(void) { airprint_http_t h=control("/api/printer-fw/auto?enabled=1");CHECK(!strcmp(h.status,"200 OK"));CHECK(consent_saved);CHECK(atomic_load(&s_auto_enabled)); }
static void disable_in_fetch(void) { airprint_http_t h=control("/api/printer-fw/auto?enabled=0");CHECK(!strcmp(h.status,"200 OK")); }
static void slow_operation(void) { now+=45*INT64_C(1000000); }
static void online_tests(void) {
 static unsigned char previous[sizeof flash];airprint_http_t h;
 reset();attach();online=true;printer_fw_poll();CHECK(!worker);CHECK(!fetch_calls);
 reset();attach();enable();printer_fw_poll();CHECK(!worker);CHECK(s_auto_attempts==0);
 reset();attach();online=true;enable();CHECK(worker);digest_mode=1;run_worker();CHECK(fetch_calls==1);CHECK(!usb_bytes);CHECK(!usb_maintenance && !net_maintenance);CHECK(((pfw_header_t*)flash)->pid==0x4117);
 now+=PFW_RETRY_US;printer_fw_poll();CHECK(worker);run_worker();CHECK(usb_bytes==sizeof body);CHECK(!strcmp(s_last_upload,"ok"));
 reset();seed(0x4117);digest_mode=1;attach();online=true;enable();CHECK(worker);run_worker();CHECK(!fetch_calls);CHECK(usb_bytes==sizeof body);
 // Existing cache is useful with consent disabled and no network.
 reset();seed(0x4117);digest_mode=1;attach();printer_fw_poll();CHECK(worker);run_worker();CHECK(!fetch_calls);CHECK(usb_bytes==sizeof body);
 for(unsigned i=0;i<7;i++) {
  reset();seed(0);memcpy(previous,flash,sizeof flash);attach();online=true;enable();
  if(i==0)fetch_error="download incomplete";
  if(i==1)fetch_hook=detach_reattach;
  if(i==2)fetch_hook=replace_model;
  if(i==3)fetch_hook=disable_in_fetch;
  if(i==4)alloc_fail=true;
  if(i==5)fetch_hook=identity_only_change;
  // i=6 downloads synthetic bytes with real SHA: must reject before erase.
  if(i<6)digest_mode=1;
  run_worker();CHECK(!erase_calls);CHECK(!usb_bytes);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(!usb_maintenance && !net_maintenance);
 }
 reset();attach();online=true;enable();gate_fail=true;run_worker();CHECK(!fetch_calls);CHECK(!erase_calls);CHECK(!usb_maintenance);
 reset();attach();online=true;enable();net_gate_fail=true;run_worker();CHECK(!fetch_calls);CHECK(!erase_calls);CHECK(!usb_maintenance && !net_maintenance);
 reset();attach();online=true;enable();fetch_error="download read failed";run_worker();CHECK(s_auto_attempts==1);
 printer_fw_poll();CHECK(!worker);CHECK(fetch_calls==1);
 for(unsigned i=0;i<2;i++){now+=PFW_RETRY_US;printer_fw_poll();CHECK(worker);run_worker();}
 now+=PFW_RETRY_US;printer_fw_poll();CHECK(!worker);CHECK(fetch_calls==3);
 h=control("/api/printer-fw/retry");CHECK(!strcmp(h.status,"202 Accepted"));CHECK(worker);run_worker();CHECK(fetch_calls==4);
 // Cooldown begins at failure completion, not before a slow network/USB call.
 reset();attach();online=true;enable();timer_step=0;fetch_hook=slow_operation;fetch_error="download read failed";run_worker();
 CHECK(s_next_attempt_us>=now+PFW_RETRY_US);now+=PFW_RETRY_US-1;printer_fw_poll();CHECK(!worker);
 reset();seed(0x4117);digest_mode=1;attach();printer_fw_poll();timer_step=0;write_hook=slow_operation;usb_write_result=ESP_FAIL;run_worker();
 CHECK(s_next_attempt_us>=now+PFW_RETRY_US);now+=PFW_RETRY_US-1;printer_fw_poll();CHECK(!worker);
 // An old failed worker must not impose its cooldown on a new attachment.
 reset();attach();online=true;enable();fetch_hook=detach_reattach;run_worker();CHECK(s_next_attempt_us==0);
 // Third download attempt must still be followed by delivery of its newly cached data.
 reset();attach();online=true;enable();fetch_error="download read failed";run_worker();
 now+=PFW_RETRY_US;printer_fw_poll();run_worker();now+=PFW_RETRY_US;fetch_error=NULL;digest_mode=1;printer_fw_poll();run_worker();
 printer_fw_poll();CHECK(worker);run_worker();CHECK(usb_bytes==sizeof body);
 reset();consent_fail=true;h=control("/api/printer-fw/auto?enabled=1");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(!atomic_load(&s_auto_enabled));CHECK(!worker);
 const char *bad[]={"/api/printer-fw/auto","/api/printer-fw/auto?enabled=2","/api/printer-fw/auto?enabled=1&enabled=0","/api/printer-fw/auto?enabled=1&%65nabled=1"};
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++){reset();h=control(bad[i]);CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(!consent_saved);}
 reset();h=control("/api/printer-fw/retry");CHECK(!strcmp(h.status,"409 Conflict"));
 reset();attach();online=true;busy=true;h=control("/api/printer-fw/auto?enabled=1");CHECK(!strcmp(h.status,"409 Conflict"));CHECK(!worker);
 reset();online=true;attach();device.pid=0x4817;enable();printer_fw_poll();CHECK(!worker);CHECK(!fetch_calls);
 reset();attach();online=true;enable();h=request("GET");CHECK(strstr(h.response,"\"auto_enabled\":true"));CHECK(strstr(h.response,"download_state"));CHECK(strstr(h.response,"download_received"));
 fetch_hook=attempt_overlap;digest_mode=1;run_worker();CHECK(!usb_maintenance && !net_maintenance);
}
static void control_safety_tests(void) {
 airprint_http_t h;
 const char *paths[]={"/api/printer-fw/auto?enabled=1","/api/printer-fw/auto?enabled=0","/api/printer-fw/retry"};
 for(size_t i=0;i<sizeof paths/sizeof paths[0];i++) {
  reset();auth_token="wrong";h=control(paths[i]);CHECK(!strcmp(h.status,"401 Unauthorized"));CHECK(!consent_saved);CHECK(!worker);CHECK(!erase_calls);
  reset();h=(airprint_http_t){.body=body,.length=1};CHECK(printer_fw_http(&h,"POST",paths[i]));CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(!consent_saved);
  reset();h=(airprint_http_t){0};CHECK(printer_fw_http(&h,"GET",paths[i]));CHECK(!strcmp(h.status,"405 Method Not Allowed"));CHECK(!consent_saved);
 }
 reset();printer_fw_start();CHECK(!atomic_load(&s_auto_enabled));CHECK(worker==fw_supervisor);
 reset();consent_saved=true;printer_fw_start();CHECK(atomic_load(&s_auto_enabled));CHECK(worker==fw_supervisor);
 reset();consent_saved=true;spawn_fail=true;printer_fw_start();CHECK(!strcmp(s_download_state,"failed"));CHECK(!worker);
 // Withdrawal during payload or header write invalidates the candidate and cannot send to USB.
 for(unsigned i=0;i<2;i++) {
  reset();attach();online=true;enable();digest_mode=1;flash_hook=disable_in_fetch;hook_header_only=i==1;
  run_worker();CHECK(erase_calls==2);CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);CHECK(!usb_bytes);CHECK(!usb_maintenance && !net_maintenance);CHECK(!strcmp(s_download_state,"failed"));
 }
 reset();attach();online=true;enable();fetch_error="download incomplete";run_worker();
 consent_fail=true;h=control("/api/printer-fw/auto?enabled=0");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(atomic_load(&s_auto_enabled));CHECK(consent_saved);
}
static void reviewed_file_test(const char *path,const char *pid_text) {
 reset();char query[80];snprintf(query,sizeof query,"/api/printer-fw?pid=%s",pid_text);uint16_t pid;
 CHECK(printer_fw_parse_pid(query,&pid));const printer_fw_profile_t *profile=printer_fw_profile(0x03f0,pid);if(!profile)return;
 FILE *f=fopen(path,"rb");CHECK(f!=NULL);if(!f)return;
 size_t n=fread(body,1,sizeof body,f);CHECK(!ferror(f));CHECK(feof(f) || fgetc(f)==EOF);fclose(f);CHECK(n==profile->length);
 airprint_http_t h={.body=body,.length=(int64_t)n};CHECK(printer_fw_http(&h,"POST",query));CHECK(!strcmp(h.status,"200 OK"));CHECK(!usb_bytes);CHECK(!worker);CHECK(strstr(h.response,"\"eligible\":true"));CHECK(!memcmp(flash+sizeof(pfw_header_t),body,n));
 static unsigned char saved[sizeof flash];memcpy(saved,flash,sizeof flash);size_t before=erase_calls;body[n/2]^=1;
 h=(airprint_http_t){.body=body,.length=(int64_t)n};CHECK(printer_fw_http(&h,"POST",query));CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(erase_calls==before);CHECK(!memcmp(saved,flash,sizeof flash));
 printf("Optional reviewed-artifact test: model=%s size=%zu; offline only, no USB\n",profile->model,n);
}
int main(int argc,char **argv) { reset();policy_tests();digest_tests();http_tests();manual_safety_tests();usb_tests();online_tests();control_safety_tests();if(argc==3)reviewed_file_test(argv[1],argv[2]);printf("printer firmware: %u checks, %u failures\n",checks,failures);return failures?1:0; }
