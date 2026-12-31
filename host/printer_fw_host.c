// No proprietary firmware: synthetic transport/storage fixtures only.
#define PRINTER_FW_HOST_TEST
static unsigned pre_calls, pre_failures;
static int pre_error, recorded_error;
static void (*pre_hook)(void);
static void usb_diag_fw_probe(unsigned attempt,int error) { (void)attempt; recorded_error=error; }
#include <stdbool.h>
#include <stdint.h>
static unsigned ready_ports, port_calls, short_write, delivered;
static bool cached_path;
static int usb_printer_port_status(uint8_t *st) { *st=++port_calls<=ready_ports?0x18:0x38; return 0; }
static unsigned usb_printer_fw_bytes(void);
static bool descriptor_path;
static void usb_diag_fw_delivery(bool cached,bool descriptor,unsigned bytes,int result) { descriptor_path=descriptor;cached_path=cached;delivered=bytes; }
#include "../src/printer_fw_store.c"
#include <assert.h>
static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); } } while (0)
static unsigned char flash[0x80000], body[129143];
static size_t hp1020_len(void){const printer_fw_profile_t*p=printer_fw_profile(0x03f0,0x2b17);return p?p->length:0;}
static esp_partition_t slot = {sizeof flash};
static usb_printer_info_t device;
static bool connected, busy, alloc_fail, read_fail, spawn_fail, corrupt_after_header, wait_begin_succeeds;
static unsigned wait_begin_calls, end_calls, header_writes, probe_calls, probe_ready_after;
static bool partition_missing, canceled_during_probe, ota_pending, preprobe_fails, preprobe_loaded;
static void (*probe_hook)(void);
static size_t last_write_offset;
static int64_t timer_step=1;
static void (*write_hook)(void), (*flush_hook)(void);
static size_t erase_calls, usb_bytes, write_calls;
static unsigned usb_printer_fw_bytes(void) { return usb_bytes-short_write; }
static int64_t now;
static void (*worker)(void*);
static void (*begin_hook)(void), (*read_hook)(void);
static int write_fail_after = -1, erase_fail_after = -1;
static unsigned digest_mode;
static uint16_t fixture_digest_pid;
static unsigned cancel_calls;
static bool late_final_read, late_hash_finish;
static bool usb_maintenance, net_maintenance, gate_fail, net_gate_fail;
static bool usb_printer_maintenance_begin(void) { if(gate_fail || usb_maintenance || busy)return false;usb_maintenance=true;return true; }
static void usb_printer_maintenance_end(void) { CHECK(usb_maintenance);usb_maintenance=false; }
static bool net_printer_maintenance_begin(void) { if(net_gate_fail || net_maintenance)return false;net_maintenance=true;return true; }
static void net_printer_maintenance_end(void) { CHECK(net_maintenance);net_maintenance=false; }
static void vTaskDelay(unsigned t) { (void)t; }

static void (*partition_hook)(void), (*flash_hook)(void);
static const char *auth_token=LAN_TOKEN;
static bool hook_header_only;
static int usb_write_result, usb_flush_result;
static const esp_partition_t *esp_partition_find_first(int a,int b,const char*c) { (void)a;(void)b;(void)c;return partition_missing?NULL:&slot; }
static int esp_partition_read(const esp_partition_t*p,size_t o,void*b,size_t n) { if(read_fail || o+n>p->size)return ESP_FAIL;memcpy(b,flash+o,n);if(partition_hook && o>=sizeof(pfw_header_t)){void(*f)(void)=partition_hook;partition_hook=NULL;f();}return 0; }
static unsigned partial_write;
static int esp_partition_write(const esp_partition_t*p,size_t o,const void*b,size_t n) {
 write_calls++;last_write_offset=o;
 bool header=o%PFW_BANK_SIZE==0, marker=o%PFW_BANK_SIZE==PFW_BANK_DATA;
 if(header)header_writes++;
 if(o+n>p->size)return ESP_FAIL;
 bool fail=write_fail_after==0;
 if(write_fail_after>0)write_fail_after--;
 size_t written=fail?(partial_write<n?partial_write:n):n;
 const uint8_t *in=b;
 for(size_t i=0;i<written;i++){if ((flash[o+i]&in[i])!=in[i]) return ESP_FAIL;flash[o+i]&=in[i];}
 if(fail)return ESP_FAIL;
 if(header && corrupt_after_header)flash[o+sizeof(pfw_header_t)+32]^=1;
 if(flash_hook && (!hook_header_only || header || marker)){void(*f)(void)=flash_hook;flash_hook=NULL;f();}
 return ESP_OK;
}
static int esp_partition_erase_range(const esp_partition_t*p,size_t o,size_t n) { CHECK(o+n<=p->size && o%PFW_SECTOR_SIZE==0 && n%PFW_SECTOR_SIZE==0);erase_calls++;if(erase_fail_after==0){memset(flash+o,255,n/2);return ESP_FAIL;}if(erase_fail_after>0)erase_fail_after--;memset(flash+o,255,n);return 0; }
static int64_t esp_timer_get_time(void) { now+=timer_step;return now; }
static const char *esp_err_to_name(int e) { (void)e;return "synthetic error"; }
static bool usb_printer_get_info(usb_printer_info_t*out) { *out=device;return connected; }
static int usb_printer_firmware_begin(uint32_t n) { (void)n;wait_begin_calls++;CHECK(atomic_load(&s_owner)==PFW_USB);CHECK(!usb_maintenance && !net_maintenance);if(begin_hook)begin_hook();if(busy && wait_begin_succeeds){busy=false;return ESP_OK;}return busy?ESP_ERR_TIMEOUT:ESP_OK; }
static bool usb_printer_job_ready(void) { return connected && !canceled_during_probe; }
// NULL reports the model's pinned runtime build; tests override it to model a
// printer that answers FWVER with an older build.
static const char *fwver_override;
static const char *model_fwver(void) {
    if (fwver_override) return fwver_override;
    const printer_fw_profile_t *p=printer_fw_profile(0x03f0,device.pid);
    return p && p->fwver ? p->fwver : "1";
}
static int usb_printer_refresh_device_id(void) {
 if (!usb_bytes) {
  pre_calls++;
  if (pre_hook) { void (*f)(void)=pre_hook;pre_hook=NULL;f(); }
  if (pre_calls<=pre_failures) return pre_error;
  if (preprobe_fails) return ESP_FAIL;
  char loaded[48];
  snprintf(loaded,sizeof loaded,preprobe_loaded?"FWVER:%s;":"",model_fwver());
  snprintf(device.device_id,sizeof device.device_id,"MFG:HP;MDL:LaserJet %s;%s",
           device.pid==0x2b17?"1020":"1018",loaded);
  return ESP_OK;
 }
 probe_calls++;
 if(probe_hook){void(*f)(void)=probe_hook;probe_hook=NULL;f();return ESP_FAIL;}
 if(!probe_ready_after || probe_calls<probe_ready_after)return ESP_FAIL;
 snprintf(device.device_id,sizeof device.device_id,"MFG:HP;FWVER:%s;",model_fwver());return ESP_OK;
}
static void usb_printer_job_end(bool b) { (void)b;end_calls++; }
static unsigned stalls_remaining, recover_calls;
static size_t stall_accept;
static bool stall_marks_recoverable, stall_recoverable;
static bool usb_printer_out_recoverable(void) { return stall_recoverable; }
static int usb_printer_recover_out_stall(void) { ++recover_calls; stall_recoverable=false; return ESP_OK; }
static int usb_printer_write(const uint8_t*b,size_t n) {
 (void)b;CHECK(atomic_load(&s_owner)==PFW_USB);
 if (stalls_remaining) {
  // A stalled endpoint accepts part of the transfer and rejects the rest.
  size_t take=stall_accept<n?stall_accept:n;
  usb_bytes+=take; stall_accept=0; --stalls_remaining;
  stall_recoverable=stall_marks_recoverable;
  return ESP_FAIL;
 }
 usb_bytes+=n;
 if(write_hook){void(*f)(void)=write_hook;write_hook=NULL;f();}
 return usb_write_result;
}
static void usb_printer_cancel(void) { cancel_calls++; }
static int usb_printer_flush(void) { if(flush_hook)flush_hook();return usb_flush_result; }
static bool usb_printer_job_active(void) { return busy; }
static bool net_printer_job_active(void) { return false; }
static bool scan_service_active(void) { return false; }
static bool web_ota_busy(void) { return false; }
static bool ota_confirmation_pending(void) { return ota_pending; }
static bool wifi_online, opt_in;
static unsigned downloads;
static const char *setting_type;
static void (*download_hook)(void);
static bool wifi_connected(void) { return wifi_online; }
static const char *airprint_http_content_type(airprint_http_t *h) { (void)h;return setting_type; }
bool printer_fw_auth_id(char out[65],bool rotate) {memset(out,rotate?'2':'1',64);out[64]=0;return true;}
bool printer_fw_auto_load(void) {return opt_in;}
bool printer_fw_auto_save(bool enabled) {opt_in=enabled;return true;}
const char *printer_fw_download(const printer_fw_profile_t *p,uint8_t *out,printer_fw_progress_t cb,void *arg) {
 downloads++;CHECK(!usb_maintenance&&!net_maintenance);
 if(download_hook) download_hook();
 if(!cb(0,p->length,arg)) return "download canceled";
 memset(out,0x5a,p->length); return cb(p->length,p->length,arg)?NULL:"download canceled";
}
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
static int psa_hash_setup(psa_hash_operation_t*c,unsigned alg) { return alg!=PSA_ALG_SHA_256 || digest_mode==2?-1:(SHA256_Init(c)?0:-1); }
static int psa_hash_update(psa_hash_operation_t*c,const unsigned char*b,size_t n) { return digest_mode==3?-1:(SHA256_Update(c,b,n)?0:-1); }
static int psa_hash_finish(psa_hash_operation_t *c,unsigned char *out,size_t cap,size_t *n)
{
    if(late_hash_finish) now+=PFW_UPLOAD_TIMEOUT_US;
    *n=0;
    if(cap<32 || digest_mode==4 || !SHA256_Final(out,c)) return -1;
    if(digest_mode==1) memcpy(out,printer_fw_profile(0x03f0,fixture_digest_pid)->sha256,32);
    *n=32;
    return PSA_SUCCESS;
}

static void reset(void) {
 usb_maintenance=net_maintenance=gate_fail=net_gate_fail=partition_missing=canceled_during_probe=ota_pending=preprobe_fails=preprobe_loaded=false;fwver_override=NULL;
 wifi_online=opt_in=false;downloads=0;download_hook=NULL;setting_type="application/x-espprint-settings";
 memset(s_download_next,0,sizeof s_download_next);printer_fw_online_init();
 ready_ports=port_calls=short_write=delivered=0;descriptor_path=cached_path=false;
 pre_calls=pre_failures=0;pre_error=ESP_ERR_TIMEOUT;pre_hook=NULL;recorded_error=0;
 probe_calls=probe_ready_after=0;probe_hook=NULL;
 memset(flash,255,sizeof flash);memset(body,0x5a,sizeof body);memset(&device,0,sizeof device);
 // Synthetic envelope only, never vendor bytes: the store refuses to push a
 // payload that is not ACL/PJL, exactly as it refuses a real wrong-format file.
 { static const char acl[]="\033%-12345X@PJL ENTER LANGUAGE=ACL"; memcpy(body,acl,sizeof acl-1); }
 connected=busy=alloc_fail=read_fail=spawn_fail=corrupt_after_header=wait_begin_succeeds=false;
 erase_calls=usb_bytes=write_calls=wait_begin_calls=end_calls=header_writes=0;last_write_offset=999;
 write_fail_after=erase_fail_after=-1;partial_write=0;worker=NULL;begin_hook=read_hook=write_hook=flush_hook=NULL;digest_mode=0;fixture_digest_pid=0x4117;stalls_remaining=recover_calls=0;stall_accept=0;stall_marks_recoverable=true;stall_recoverable=false;
 late_final_read=late_hash_finish=false;cancel_calls=0;partition_hook=flash_hook=NULL;hook_header_only=false;auth_token=LAN_TOKEN;usb_write_result=usb_flush_result=0;now=0;timer_step=1;atomic_store(&s_owner,PFW_IDLE);printer_fw_on_disconnect();set_upload_state("idle","");
}
static airprint_http_t post(const char*path) { airprint_http_t h={.body=body,.length=sizeof body};CHECK(printer_fw_http(&h,"POST",path));return h; }
static airprint_http_t request(const char*method) { airprint_http_t h={0};CHECK(printer_fw_http(&h,method,"/api/printer-fw"));return h; }
static void seed(uint16_t pid) {
 const printer_fw_profile_t *p=printer_fw_profile(0x03f0,pid);
 pfw_header_t hdr={.magic=PFW_MAGIC,.vid=0x03f0,.pid=pid,.length=p?p->length:sizeof body};
 hdr.crc32=crc32_update(0,body,hdr.length);memcpy(flash,&hdr,sizeof hdr);memcpy(flash+sizeof hdr,body,hdr.length);
}
static void attach(void) { connected=true;device.vid=0x03f0;device.pid=0x4117; }
static void detach_reattach(void) { printer_fw_on_disconnect();connected=true; }
static void install_partition_detach(void) { partition_hook=detach_reattach; }
static void swap_at_marker(void) { if (last_write_offset % PFW_BANK_SIZE == PFW_BANK_DATA) detach_reattach(); else flash_hook=swap_at_marker; }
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
 const char *bad[]={"", "?pid=", "?pid=0", "?pid=0000", "?pid=14117", "?pid=0x4117", "?pid=4117x", "?pid=+4117", "?pid=-4117", "?pid=4117%00", "?pid=4117%", "?pid=4117%ZZ", "?pid=4217", "?pid=4317", "?pid=0517", "?pid=4117&pid=4117", "?pid=4117&%70id=2b17", "?pid=4117&pid", "?pid=4117&pid="};
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++)CHECK(!printer_fw_parse_pid(bad[i],&pid));
 CHECK(printer_fw_parse_pid("?pid=%34%31%31%37",&pid) && pid==0x4117);
 CHECK(printer_fw_parse_pid("?name=a%2B.dl&pid=2B17",&pid) && pid==0x2b17);
 CHECK(printer_fw_parse_pid("?pid=4817",&pid) && pid==0x4817);
 CHECK(printer_fw_parse_pid("?pid=4917",&pid) && pid==0x4917);
 CHECK(!printer_fw_parse_pid("?pid=4117",NULL));
 CHECK(!printer_fw_profile(0x04a9,0x4117));CHECK(!printer_fw_profile(0x03f0,0));
 const printer_fw_profile_t *a=printer_fw_profile(0x03f0,0x4117),*b=printer_fw_profile(0x03f0,0x2b17);
 CHECK(a && b);CHECK(!printer_fw_payload_error(0x03f0,a->pid,a->length,a->sha256));
 CHECK(!printer_fw_payload_error(0x03f0,b->pid,b->length,b->sha256));
 CHECK(!printer_fw_payload_error(0x03f0,0x4817,a->length,a->sha256));
 CHECK(printer_fw_payload_error(0x03f0,0,a->length,a->sha256));
 CHECK(printer_fw_payload_error(0x03f0,0x0517,a->length,a->sha256));
 CHECK(!printer_fw_conflicting_model(0x03f0,0x2b17,"HP LaserJet 1020"));
 CHECK(!printer_fw_conflicting_model(0x03f0,0x2b17,""));
 CHECK(printer_fw_conflicting_model(0x03f0,0x2b17,"HP LaserJet 1018"));
 CHECK(printer_fw_conflicting_model(0x03f0,0x4817,"LaserJet P1008"));
 CHECK(!printer_fw_payload_error(0x03f0,a->pid,b->length,a->sha256));
 CHECK(!printer_fw_payload_error(0x03f0,a->pid,a->length,b->sha256));
 uint8_t changed[32];memcpy(changed,a->sha256,32);changed[31]^=1;
 CHECK(!printer_fw_payload_error(0x03f0,a->pid,a->length,changed));
 char out[8];CHECK(printer_fw_query("?name=12345678","name",out,sizeof out)==-1);
 CHECK(printer_fw_query("?name=one&name=two","name",out,sizeof out)==-1);
 CHECK(printer_fw_query("?name=%00","name",out,sizeof out)==-1);
 uint8_t id[]={0,10,'F','W','V','E','R',':','1',';'};
 char reply[9];
 CHECK(printer_fw_decode_device_id(id,sizeof id,reply,sizeof reply));
 CHECK(!strcmp(reply,"FWVER:1;"));
 CHECK(!printer_fw_decode_device_id(id,sizeof id-1,reply,sizeof reply));
 CHECK(!printer_fw_decode_device_id(id,sizeof id,reply,sizeof reply-1));
 id[8]=0;CHECK(!printer_fw_decode_device_id(id,sizeof id,reply,sizeof reply));
 id[1]=1;CHECK(!printer_fw_decode_device_id(id,sizeof id,reply,sizeof reply));
}
static void digest_tests(void) {
 static const uint8_t expected[32]={0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
 psa_hash_operation_t c=PSA_HASH_OPERATION_INIT;uint8_t out[32];CHECK(fw_hash_start(&c));CHECK(!psa_hash_update(&c,(const uint8_t*)"a",1));CHECK(!psa_hash_update(&c,(const uint8_t*)"bc",2));CHECK(fw_hash_finish(&c,out));CHECK(!memcmp(expected,out,32));CHECK(!psa_hash_abort(&c));
 CHECK(crc32_update(0,(const uint8_t*)"123456789",9)==0xcbf43926);
}
static void http_tests(void) {
 static unsigned char previous[sizeof flash];
 const char *bad[]={"?name=fixture.dl","?pid=0","?pid=14117","?pid=4117junk","?pid=4117&pid=2b17","?pid=0517","?pid=4117&name=%00","?pid=4117&name=one&name=two"};
 for(size_t i=0;i<sizeof bad/sizeof bad[0];i++){
  reset();seed(0);memcpy(previous,flash,sizeof flash);char path[128];snprintf(path,sizeof path,"/api/printer-fw%s",bad[i]);airprint_http_t h=post(path);
  CHECK(!strcmp(h.status,"400 Bad Request"));CHECK(erase_calls==0);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(atomic_load(&s_owner)==PFW_IDLE);
 }
 reset();seed(0);memcpy(previous,flash,sizeof flash);airprint_http_t h=post("/api/printer-fw?pid=4117&name=sihp1018.dl");
 CHECK(!strcmp(h.status,"200 OK"));CHECK(erase_calls==2);CHECK(worker==NULL); /* an unreviewed payload is now accepted */
 for(unsigned mode=0;mode<6;mode++){
  reset();seed(0);memcpy(previous,flash,sizeof flash);
  if(mode==0)alloc_fail=true;else if(mode==1)read_fail=true;else if(mode>=2 && mode<=4)digest_mode=mode;else timer_step=PFW_UPLOAD_TIMEOUT_US;
  h=post("/api/printer-fw?pid=4117");CHECK(strcmp(h.status,"200 OK"));CHECK(erase_calls==0);CHECK(!memcmp(previous,flash,sizeof flash));CHECK(atomic_load(&s_owner)==PFW_IDLE);
 }
 reset();h=(airprint_http_t){.body=body,.length=1024};CHECK(printer_fw_http(&h,"POST","/api/printer-fw?pid=4117"));CHECK(!strcmp(h.status,"200 OK"));CHECK(erase_calls==2);
 // Synthetic acceptance only: digest adapter substitutes a policy hash, never vendor bytes.
 reset();digest_mode=1;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"200 OK"));CHECK(erase_calls==2);CHECK(last_write_offset==PFW_BANK_SIZE+PFW_BANK_DATA);CHECK(header_writes==1);CHECK(((pfw_header_t*)(flash+PFW_BANK_SIZE))->pid==0x4117);CHECK(strstr(h.response,"\"eligible\":true"));
 reset();digest_mode=1;write_fail_after=0;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);CHECK(atomic_load(&s_owner)==PFW_IDLE);
 reset();digest_mode=1;write_fail_after=32;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);
 reset();digest_mode=1;corrupt_after_header=true;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"500 Internal Server Error"));CHECK(((pfw_header_t*)flash)->magic!=PFW_MAGIC);
 reset();seed(0);h=request("GET");CHECK(strstr(h.response,"\"stored\":true"));CHECK(strstr(h.response,"\"eligible\":false"));CHECK(strstr(h.response,"legacy wildcard"));CHECK(!erase_calls);
 reset();seed(0x4117);h=request("HEAD");CHECK(strstr(h.response,"\"eligible\":true"));
 reset();digest_mode=1;attach();read_hook=attempt_overlap;h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"200 OK"));CHECK(!worker);printer_fw_poll();CHECK(worker!=NULL);run_worker();CHECK(usb_bytes==sizeof body);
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
 CHECK(!usb_maintenance && !net_maintenance);CHECK(!worker);printer_fw_poll();CHECK(worker);run_worker();CHECK(usb_bytes==sizeof body);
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
  if(i==5)ota_pending=true; /* an unreviewed digest is no longer a failure mode */
  if(i==6)timer_step=PFW_UPLOAD_TIMEOUT_US;
  if(i==7)write_fail_after=0;
  if(i==8)write_fail_after=32;
  if(i==9)corrupt_after_header=true;
  h=post("/api/printer-fw?pid=4117");CHECK(strcmp(h.status,"200 OK"));
  CHECK(!usb_maintenance && !net_maintenance);CHECK(atomic_load(&s_owner)==PFW_IDLE);
  if(i<7){CHECK(!erase_calls);CHECK(!memcmp(previous,flash,sizeof flash));}
 }
 reset();h=(airprint_http_t){.body=body,.length=1024};CHECK(printer_fw_http(&h,"POST","/api/printer-fw?pid=4117"));
 CHECK(!strcmp(h.status,"200 OK"));CHECK(!usb_maintenance && !net_maintenance);
 // A complete last read or hash finalization can still finish too late.
 for(unsigned i=0;i<2;i++) {
  reset();seed(0);memcpy(previous,flash,sizeof flash);digest_mode=1;
  late_final_read=i==0;late_hash_finish=i==1;
  h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"408 Request Timeout"));
  CHECK(strstr(h.response,"upload timed out"));CHECK(!erase_calls);CHECK(!memcmp(previous,flash,sizeof flash));
  CHECK(!usb_maintenance && !net_maintenance);CHECK(atomic_load(&s_owner)==PFW_IDLE);CHECK(!worker);
 }
}
static void cancel_during_probe(void) { canceled_during_probe=true; }
static void coldboot_wait_and_readiness_tests(void) {
 reset();digest_mode=1;seed(0x4117);attach();busy=true;wait_begin_succeeds=true;
 printer_fw_maybe_upload_async(&device);run_worker();
 CHECK(wait_begin_calls==1 && usb_bytes==sizeof body);
 CHECK(!strcmp(s_last_upload,"sent_unconfirmed"));CHECK(probe_calls==8);
 CHECK(printer_fw_needs_upload(device.vid,device.pid,device.device_id));
 CHECK(!printer_fw_ready_for_jobs());
 now+=PFW_RETRY_US;printer_fw_poll();CHECK(!worker);CHECK(usb_bytes==sizeof body);
 reset();digest_mode=1;seed(0x4117);attach();probe_ready_after=2;
 printer_fw_poll();run_worker();CHECK(probe_calls==2);CHECK(!strcmp(s_last_upload,"ready"));CHECK(printer_fw_ready_for_jobs());
 reset();digest_mode=1;seed(0x4117);attach();busy=true;
 printer_fw_poll();run_worker();CHECK(!usb_bytes && !probe_calls);CHECK(!strcmp(s_last_upload,"failed"));
 reset();digest_mode=1;seed(0x4117);attach();probe_hook=detach_reattach;
 printer_fw_poll();run_worker();CHECK(!printer_fw_ready_for_jobs());CHECK(!s_write_attempted);
 reset();digest_mode=1;seed(0x4117);attach();probe_hook=cancel_during_probe;
 printer_fw_poll();run_worker();CHECK(!strcmp(s_last_upload,"failed"));
 now+=PFW_RETRY_US;printer_fw_poll();CHECK(!worker);
 reset();digest_mode=1;seed(0x4117);attach();usb_write_result=ESP_FAIL;
 printer_fw_poll();run_worker();CHECK(strstr(s_last_error,"not retried"));
 now+=PFW_RETRY_US;printer_fw_poll();CHECK(!worker);CHECK(usb_bytes==PFW_SECTOR_SIZE);
 reset();digest_mode=1;seed(0x4117);attach();busy=true;
 printer_fw_poll();run_worker();CHECK(!usb_bytes);busy=false;
 now+=PFW_RETRY_US;printer_fw_poll();CHECK(worker);run_worker();CHECK(usb_bytes==sizeof body);
 CHECK(!printer_fw_needs_upload(0x03f0,0x4117,"MFG:HP;FWVER:1.0"));
 CHECK(printer_fw_needs_upload(0x03f0,0x4117,"MFG:HP;FWVER:1\r2;"));
 CHECK(printer_fw_needs_upload(0x03f0,0x4117,"XFWVER:1.0;"));
 CHECK(printer_fw_needs_upload(0x03f0,0x4117,"MDL:contains FWVER:1.0;FWVER:  ;"));
 CHECK(!printer_fw_needs_upload(0x03f0,0x4117," MFG:HP; fwver:1.0;"));
 reset();digest_mode=1;seed(0x4117);attach();preprobe_fails=true;
 printer_fw_poll();run_worker();CHECK(!usb_bytes && !printer_fw_ready_for_jobs());
 reset();digest_mode=1;seed(0x4117);attach();preprobe_loaded=true;
 printer_fw_poll();run_worker();CHECK(!usb_bytes && printer_fw_ready_for_jobs());
 reset();attach();device.pid=0x4017;CHECK(printer_fw_ready_for_jobs());
}

// Synthetic 1020 at the USB device-info/write hooks of the firmware store.
static void hp1020_coldboot_test(void) {
 const char *cold="MFG:HP;MDL:LaserJet 1020;CMD:ACL;";
 // No IEEE 1284 ID at enumeration: require a transport failure and exact USB descriptors.
 for(unsigned scenario=0;scenario<14;scenario++) {
  reset();digest_mode=1;fixture_digest_pid=scenario==1?0x4117:0x2b17;
  seed(fixture_digest_pid);attach();device.pid=fixture_digest_pid;
  strcpy(device.manufacturer,"Hewlett-Packard");
  strcpy(device.product,scenario==1?"LaserJet 1018":"HP LaserJet 1020");
  device.raw_stream=device.id_transport_failed=true;
  pre_failures=3;ready_ports=3;
  switch(scenario) {
   case 2: device.id_transport_failed=false;break;
   case 3: device.raw_stream=false;break;
   case 4: strcat(device.product," Plus");break;
   case 5: strcpy(device.manufacturer,"Other");break;
   case 6: strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");break;
   case 7: pre_error=ESP_ERR_INVALID_SIZE;break;
   case 8: pre_hook=detach_reattach;break;
   case 9: ready_ports=0;break;
   case 10: pre_failures=0;preprobe_loaded=true;break;
   case 11: s_ever_written=true;break;
   case 12: pre_failures=0;strcpy(device.product,"HP LaserJet 1018");break;
   case 13: pre_failures=0;break;
  }
  printer_fw_poll();run_worker();
  CHECK(descriptor_path==(scenario<2));
  CHECK(usb_bytes==((scenario<2 || scenario==13)?printer_fw_profile(device.vid,device.pid)->length:0));
  CHECK(printer_fw_ready_for_jobs()==(scenario<2 || scenario==10 || scenario==13));
  if(scenario<2) CHECK(!strcmp(s_last_upload,"compat_ready"));
 }
 // 1018 uses the same delivery policy, with a different pinned length.
 reset();digest_mode=1;seed(0x4117);attach();
 strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");pre_failures=3;ready_ports=3;
 printer_fw_poll();run_worker();
 CHECK(cached_path && delivered==sizeof body && printer_fw_ready_for_jobs());
 CHECK(!strcmp(s_last_upload,"compat_ready"));
 // Production ID, repeated EP0 errors, then a separate port-status transaction.
 for (unsigned scenario=0;scenario<13;scenario++) {
  reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
  strcpy(device.device_id,"MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;");
  pre_failures=3;ready_ports=3;
  switch(scenario) {
   case 0: break;
   case 1: ready_ports=0;break;
   case 2: strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");break;
   case 3: s_ever_written=true;break;
   case 4: short_write=1;break;
   case 5: ready_ports=2;break;
   case 6: pre_error=ESP_FAIL;probe_ready_after=1;break;
   case 7: pre_failures=0;break;
   case 8: pre_error=ESP_ERR_INVALID_SIZE;break;
   case 9: strcat(device.device_id," FWVER: ;");break;
   case 10: pre_hook=detach_reattach;break;
   case 11: pre_hook=cancel_during_probe;break;
   case 12: strcat(device.device_id,"MDL:LaserJet 1018;");break;
  }
  printer_fw_poll();run_worker();
  bool sent=scenario==0 || (scenario>=4 && scenario<=7);
  CHECK(usb_bytes==(sent?hp1020_len():0));
  CHECK(cached_path==(sent && scenario!=7));
  CHECK(delivered==usb_bytes-short_write);
  CHECK(printer_fw_ready_for_jobs()==(scenario==0 || scenario==6 || scenario==7));
  if(scenario==0 || scenario==7) {
   CHECK(!strcmp(s_last_upload,"compat_ready"));
   CHECK(strstr(request("GET").response,"\"usb_needs_fw\":false"));
  }
  if(sent) { now+=PFW_RETRY_US;printer_fw_poll();CHECK(!worker && usb_bytes==hp1020_len()); }
  if (scenario==5 || scenario==4) {
   ready_ports=100;now+=PFW_RETRY_US;printer_fw_poll();
   CHECK(printer_fw_ready_for_jobs()==(scenario==5));
   CHECK(!worker && usb_bytes==hp1020_len());
  }
  printer_fw_on_disconnect();strcpy(device.device_id,cold);CHECK(!printer_fw_ready_for_jobs());
 }
 for (unsigned scenario=0;scenario<6;scenario++) {
  reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
  strcpy(device.device_id,cold);pre_failures=2;probe_ready_after=1;
  if (scenario==1) pre_hook=detach_reattach;
  if (scenario==2) pre_hook=cancel_during_probe;
  if (scenario==3) pre_error=ESP_ERR_NO_MEM;
  if (scenario==4) {pre_failures=3;pre_error=ESP_ERR_INVALID_SIZE;}
  if (scenario==5) preprobe_loaded=true;
  printer_fw_poll();run_worker();
  CHECK(pre_calls==((scenario==0 || scenario>=4)?3:1));
  CHECK(usb_bytes==(scenario==0?hp1020_len():0));
  CHECK(end_calls==1);
  if (scenario==0 || scenario==5) CHECK(printer_fw_ready_for_jobs());
  if (scenario==4) CHECK(recorded_error==ESP_ERR_INVALID_SIZE && strstr(s_last_error,"synthetic error"));
 }
 reset();digest_mode=1;seed(0x4117);attach();device.pid=0x2b17;strcpy(device.device_id,cold);
 CHECK(!printer_fw_ready_for_jobs());
 printer_fw_poll();CHECK(!worker && !usb_bytes); // A 1018 cache cannot serve the 1020.

 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1020;FWVER: ;");
 CHECK(!printer_fw_ready_for_jobs());
 strcpy(device.device_id,cold);
 probe_ready_after=2;
 printer_fw_poll();CHECK(!printer_fw_ready_for_jobs());run_worker();
 CHECK(usb_bytes==hp1020_len() && probe_calls==2 && end_calls==1);
 CHECK(!strcmp(s_last_upload,"ready") && printer_fw_ready_for_jobs());
 printer_fw_on_disconnect();connected=false;
 CHECK(!printer_fw_ready_for_jobs());
 connected=true;strcpy(device.device_id,cold);
 CHECK(!printer_fw_ready_for_jobs()); // Readiness cannot carry across a cold reconnect.

 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,cold);
 printer_fw_poll();run_worker();
 CHECK(usb_bytes==hp1020_len() && probe_calls==8);
 CHECK(!strcmp(s_last_upload,"sent_unconfirmed") && !printer_fw_ready_for_jobs());
 // Busy polls must not postpone the first available confirmation or resend RAM firmware.
 busy=true;probe_ready_after=10;printer_fw_poll();CHECK(probe_calls==8);
 busy=false;now+=2000000;printer_fw_poll();
 CHECK(probe_calls==9 && !printer_fw_ready_for_jobs());
 now+=2000000;printer_fw_poll();CHECK(probe_calls==9);
 now+=8000000;printer_fw_poll();
 CHECK(probe_calls==10 && printer_fw_ready_for_jobs());
 CHECK(!strcmp(s_last_upload,"ready") && usb_bytes==hp1020_len() && !worker);
}

static void usb_tests(void) {
 reset();seed(0);attach();printer_fw_maybe_upload_async(&device);CHECK(!worker);CHECK(!usb_bytes);
 reset();seed(0x4117);attach();printer_fw_maybe_upload_async(&device);CHECK(worker);run_worker();CHECK(usb_bytes==sizeof body); /* cached payload is delivered without a pin */
 reset();digest_mode=1;seed(0x4117);attach();printer_fw_maybe_upload_async(&device);CHECK(worker);attempt_overlap();run_worker();CHECK(usb_bytes==sizeof body);CHECK(wait_begin_calls==1 && end_calls==1);CHECK(!strcmp(s_last_upload,"sent_unconfirmed"));CHECK(printer_fw_needs_upload(device.vid,device.pid,device.device_id));
 reset();digest_mode=1;seed(0x4117);attach();spawn_fail=true;printer_fw_maybe_upload_async(&device);CHECK(!worker);CHECK(atomic_load(&s_owner)==PFW_IDLE);
 void (*hooks[])(void)={detach_reattach,replace_model,identity_only_change,attempt_overlap};
 for(size_t i=0;i<sizeof hooks/sizeof hooks[0];i++){
  reset();digest_mode=1;seed(0x4117);attach();begin_hook=hooks[i];printer_fw_maybe_upload_async(&device);run_worker();CHECK(end_calls==1);
  if(i==3){CHECK(usb_bytes==sizeof body);CHECK(!strcmp(s_last_upload,"sent_unconfirmed"));}else{CHECK(!usb_bytes);CHECK(i<2?!s_last_upload[0]:!strcmp(s_last_upload,"failed"));CHECK(!s_write_attempted);}
 }
 reset();digest_mode=1;seed(0x4117);attach();printer_fw_maybe_upload_async(&device);detach_reattach();run_worker();CHECK(!wait_begin_calls);CHECK(!usb_bytes);
 reset();digest_mode=1;seed(0x4117);attach();write_hook=detach_reattach;printer_fw_maybe_upload_async(&device);run_worker();CHECK(usb_bytes==PFW_SECTOR_SIZE);CHECK(!s_write_attempted);CHECK(!s_last_upload[0]);
 reset();digest_mode=1;seed(0x4117);attach();flush_hook=detach_reattach;printer_fw_maybe_upload_async(&device);run_worker();CHECK(!s_write_attempted);CHECK(!s_last_upload[0]);
 reset();digest_mode=1;seed(0x4117);attach();flush_hook=identity_only_change;printer_fw_maybe_upload_async(&device);run_worker();CHECK(s_write_attempted);CHECK(!strcmp(s_last_upload,"failed"));
 reset();digest_mode=1;seed(0x4117);attach();strcpy(device.device_id,"MFG:HP;FWVER:1;");printer_fw_maybe_upload_async(&device);CHECK(!worker);
 // A detach while the slot read is in progress must be checked before the write.
 reset();digest_mode=1;seed(0x4117);attach();printer_fw_maybe_upload_async(&device);begin_hook=NULL;partition_hook=NULL;
 // Install the read hook only after the worker has validated the stored payload.
 begin_hook=install_partition_detach;run_worker();CHECK(!usb_bytes);CHECK(cancel_calls==1);
 reset();digest_mode=1;seed(0x4117);attach();usb_write_result=ESP_FAIL;printer_fw_maybe_upload_async(&device);run_worker();CHECK(cancel_calls==1);CHECK(end_calls==1);CHECK(s_write_attempted);
 reset();digest_mode=1;seed(0x4117);attach();usb_flush_result=ESP_FAIL;printer_fw_maybe_upload_async(&device);run_worker();CHECK(cancel_calls==1);CHECK(s_write_attempted);
 reset();CHECK(!printer_fw_needs_upload(0x04a9,0x4117,""));CHECK(printer_fw_needs_upload(0x03f0,0x4817,""));
}
static void cache_only_tests(void) {
 reset();attach();strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");wifi_online=true;printer_fw_poll();CHECK(!downloads);
 airprint_http_t h={0};setting_type="text/plain";CHECK(printer_fw_http(&h,"POST","/api/printer-fw/auto?enabled=1"));CHECK(!strcmp(h.status,"415 Unsupported Media Type"));
 setting_type="application/x-espprint-settings";CHECK(printer_fw_http(&h,"POST","/api/printer-fw/auto?enabled=1"));CHECK(!strcmp(h.status,"200 OK")&&opt_in);
 digest_mode=1;printer_fw_poll();CHECK(downloads==1&&erase_calls==2);CHECK(!worker);printer_fw_poll();CHECK(worker);CHECK(downloads==1);
 reset();attach();strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");wifi_online=opt_in=true;printer_fw_online_init();digest_mode=1;seed(0x4117);printer_fw_poll();CHECK(worker&&!downloads);
 reset();attach();strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");wifi_online=opt_in=true;printer_fw_online_init();download_hook=detach_reattach;printer_fw_poll();CHECK(downloads==1&&!erase_calls);printer_fw_poll();CHECK(downloads==1);
 reset();attach();strcpy(device.device_id,"MFG:HP;MDL:LaserJet 1018;");wifi_online=opt_in=ota_pending=true;printer_fw_online_init();printer_fw_poll();CHECK(!downloads);
 reset();printer_fw_start();CHECK(worker==fw_supervisor);
 reset();spawn_fail=true;printer_fw_start();CHECK(!strcmp(s_last_upload,"failed"));CHECK(!worker);
}
static void enrollment_tests(void) {
 reset();
 const char *path="/api/printer-fw/authorization";
 wifi_online=true;
 airprint_http_t h={0};
 CHECK(printer_fw_http(&h,"GET",path)); CHECK(!strcmp(h.status,"405 Method Not Allowed"));
 auth_token="bad";
 CHECK(printer_fw_http(&h,"POST",path)); CHECK(!strcmp(h.status,"401 Unauthorized"));
 auth_token=LAN_TOKEN;
 setting_type="text/plain";
 CHECK(printer_fw_http(&h,"POST",path)); CHECK(!strcmp(h.status,"415 Unsupported Media Type"));
 setting_type="application/x-espprint-settings";
 CHECK(printer_fw_http(&h,"POST","/api/printer-fw/authorization?rotate=9")); CHECK(!strcmp(h.status,"400 Bad Request"));
 CHECK(printer_fw_http(&h,"POST",path)); CHECK(!strcmp(h.status,"200 OK") && strstr(h.response,"enrollment_id"));
 CHECK(printer_fw_http(&h,"POST","/api/printer-fw/authorization?rotate=1")); CHECK(!strcmp(h.status,"200 OK") && strstr(h.response,"22222"));
 CHECK(!downloads && !erase_calls);
 h=request("GET"); CHECK(!strstr(h.response,"enrollment_id") && !strstr(h.response,"22222"));
}

static void replacement_tests(void) {
 static uint8_t old[0x40000];
 for (int fail=0;fail<=34;fail++) {
  reset();seed(0);memcpy(old,flash,sizeof old);digest_mode=1;write_fail_after=fail;
  airprint_http_t h=post("/api/printer-fw?pid=4117");
  CHECK(!memcmp(old,flash,sizeof old));
  CHECK(!strcmp(h.status,fail<34?"500 Internal Server Error":"200 OK"));
  h=request("GET");CHECK(strstr(h.response,fail<34?"legacy wildcard":"\"eligible\":true"));
 }
 for (unsigned bytes=0;bytes<sizeof(pfw_commit_t);bytes++) {
  reset();seed(0);digest_mode=1;write_fail_after=33;partial_write=bytes;
  airprint_http_t h=post("/api/printer-fw?pid=4117");
  CHECK(!strcmp(h.status,"500 Internal Server Error"));
  h=request("GET");CHECK(strstr(h.response,"legacy wildcard"));
 }
 reset();seed(0);digest_mode=1;CHECK(!strcmp(post("/api/printer-fw?pid=4117").status,"200 OK"));
 CHECK(!strcmp(post("/api/printer-fw?pid=4117&name=second.dl").status,"200 OK"));
 airprint_http_t h=request("GET");CHECK(strstr(h.response,"second.dl"));
 h=request("DELETE");CHECK(!strcmp(h.status,"200 OK"));CHECK(strstr(h.response,"\"stored\":false"));
 reset();seed(0);memcpy(old,flash,sizeof old);attach();identity_only_change();digest_mode=1;
 h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"409 Conflict"));CHECK(!erase_calls);
 reset();seed(0);memcpy(old,flash,sizeof old);attach();read_hook=detach_reattach;digest_mode=1;
 h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"409 Conflict"));CHECK(!memcmp(old,flash,sizeof old));
 // Reused inactive bank can contain a previous commit marker: fail during
 // either erase, then select again using only flash (as at restart).
 for (int fail=0;fail<2;fail++) {
  reset();digest_mode=1;
  CHECK(!strcmp(post("/api/printer-fw?pid=4117&name=first.dl").status,"200 OK"));
  CHECK(!strcmp(post("/api/printer-fw?pid=4117&name=second.dl").status,"200 OK"));
  memcpy(old,flash,sizeof old);erase_fail_after=fail;
  h=post("/api/printer-fw?pid=4117&name=third.dl");CHECK(!strcmp(h.status,"500 Internal Server Error"));
  CHECK(!memcmp(old,flash,sizeof old));h=request("GET");CHECK(strstr(h.response,"second.dl"));
 }
 reset();seed(0);digest_mode=1;
 CHECK(!strcmp(post("/api/printer-fw?pid=4117").status,"200 OK"));
 CHECK(!strcmp(request("DELETE").status,"200 OK"));
 write_fail_after=33;partial_write=9;
 CHECK(!strcmp(post("/api/printer-fw?pid=4117").status,"500 Internal Server Error"));
 h=request("GET");CHECK(strstr(h.response,"\"stored\":false"));
 reset();seed(0);digest_mode=1;
 ((pfw_header_t*)flash)->length=PFW_BANK_SIZE;
 h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"409 Conflict"));CHECK(!h.pos && !erase_calls);
 CHECK(!strcmp(request("DELETE").status,"200 OK"));
 CHECK(!strcmp(post("/api/printer-fw?pid=4117").status,"200 OK"));
 reset();seed(0);digest_mode=1;attach();flash_hook=swap_at_marker;hook_header_only=true;
 h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"200 OK"));CHECK(!worker && !usb_bytes);
 // The exact-model cache is independent of the original request's USB session.
 // The later supervisor may initialize the new attachment after re-probing it.
 preprobe_loaded=true;printer_fw_poll();run_worker();CHECK(!usb_bytes);
 reset();seed(0);digest_mode=1;ota_pending=true;
 CHECK(!strcmp(post("/api/printer-fw?pid=4117").status,"409 Conflict"));
 CHECK(!strcmp(request("DELETE").status,"409 Conflict"));CHECK(!erase_calls);
 reset();
 pfw_header_t h0={.magic=PFW_MAGIC,.vid=0x03f0,.length=sizeof flash-sizeof h0};
 h0.crc32=crc32_update(0,flash+sizeof h0,h0.length);memcpy(flash,&h0,sizeof h0);
 CHECK(!strcmp(request("DELETE").status,"409 Conflict"));CHECK(!erase_calls);
 h=request("GET");CHECK(strstr(h.response,"legacy wildcard"));
 reset();seed(0);digest_mode=1;read_hook=attach;
 h=post("/api/printer-fw?pid=4117");CHECK(!strcmp(h.status,"409 Conflict"));CHECK(!erase_calls);
 reset();partition_missing=true;h=request("GET");CHECK(strstr(h.response,"\"supported\":false"));
 CHECK(!strcmp(post("/api/printer-fw?pid=4117").status,"503 Service Unavailable"));
}
static void reviewed_file_test(const char *path,const char *pid_text) {
 reset();char query[80];snprintf(query,sizeof query,"/api/printer-fw?pid=%s",pid_text);uint16_t pid;
 CHECK(printer_fw_parse_pid(query,&pid));const printer_fw_profile_t *profile=printer_fw_profile(0x03f0,pid);if(!profile)return;
 FILE *f=fopen(path,"rb");CHECK(f!=NULL);if(!f)return;
 size_t n=fread(body,1,sizeof body,f);CHECK(!ferror(f));CHECK(feof(f) || fgetc(f)==EOF);fclose(f);CHECK(n==profile->length);
 airprint_http_t h={.body=body,.length=(int64_t)n};CHECK(printer_fw_http(&h,"POST",query));CHECK(!strcmp(h.status,"200 OK"));CHECK(!usb_bytes);CHECK(!worker);CHECK(strstr(h.response,"\"eligible\":true"));CHECK(!memcmp(flash+PFW_BANK_SIZE+sizeof(pfw_header_t),body,n));
 static unsigned char saved[sizeof flash];memcpy(saved,flash,sizeof flash);size_t before=erase_calls;body[n/2]^=1;
 h=(airprint_http_t){.body=body,.length=(int64_t)n};CHECK(printer_fw_http(&h,"POST",query));CHECK(!strcmp(h.status,"200 OK"));CHECK(erase_calls>before); /* a modified payload is no longer rejected */
 printf("Optional reviewed-artifact test: model=%s size=%zu; offline only, no USB\n",profile->model,n);
}
static void fwver_gate_tests(void) {
 // A 1020 that answers FWVER with an older build renders blank pages: it must
 // not be treated as ready, and it must not be re-pushed while it is running.
 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,"MFG:HP;MDL:HP LaserJet 1020;FWVER:20041129;");
 CHECK(!printer_fw_ready_for_jobs());
 CHECK(!printer_fw_needs_upload(0x03f0,0x2b17,device.device_id));
 printer_fw_maybe_upload_async(&device);CHECK(!worker);CHECK(!usb_bytes);
 // The pinned build is ready.
 strcpy(device.device_id,"MFG:HP;MDL:HP LaserJet 1020;FWVER:20080222;");
 CHECK(printer_fw_ready_for_jobs());
 // A cold printer still needs the upload.
 strcpy(device.device_id,"MFG:HP;MDL:HP LaserJet 1020;");
 CHECK(!printer_fw_ready_for_jobs());
 CHECK(printer_fw_needs_upload(0x03f0,0x2b17,device.device_id));
 // 1018 pins no runtime build, so any FWVER stays ready exactly as before.
 reset();attach();
 strcpy(device.device_id,"MFG:HP;MDL:HP LaserJet 1018;FWVER:1;");
 CHECK(printer_fw_ready_for_jobs());
 reset(); // do not leak digest_mode into the following suites
}

static void format_gate_tests(void) {
 // A stored payload whose envelope the printer cannot execute must never reach
 // USB: the printer would accept and echo it and could need a power cycle.
 reset();digest_mode=1;fixture_digest_pid=0x2b17;attach();device.pid=0x2b17;
 memset(body,0x5a,sizeof body);body[0]=0x7f;body[1]='E';body[2]='L';body[3]='F';
 seed(0x2b17);
 strcpy(device.device_id,"MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;");
 pre_failures=3;ready_ports=3;
 printer_fw_poll();run_worker();
 CHECK(!usb_bytes && !wait_begin_calls && !s_write_attempted);
 CHECK(!strcmp(s_last_upload,"failed"));
 CHECK(strstr(s_last_error,"bare ELF") && strstr(s_last_error,"ACL/PJL"));
 // HTTP upload also refuses a bare ELF or unpushable archive before touching flash.
 reset();memset(body,0x5a,sizeof body);body[0]=0x7f;body[1]='E';body[2]='L';body[3]='F';
 airprint_http_t bad_fmt=post("/api/printer-fw?pid=2b17");
 CHECK(!strcmp(bad_fmt.status,"400 Bad Request") && !erase_calls && strstr(bad_fmt.response,"bare ELF"));
 // Same attachment with the synthetic ACL/PJL envelope is delivered.
 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,"MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;");
 pre_failures=3;ready_ports=3;
 printer_fw_poll();run_worker();
 CHECK(usb_bytes==hp1020_len());
 reset();
}

static void stall_recovery_tests(void) {
 // A stall mid-transfer is recovered and delivery resumes from the accepted
 // offset, so every byte reaches the printer exactly once.
 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,"MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;");
 pre_failures=3;ready_ports=3;
 stalls_remaining=1;stall_accept=1000;stall_marks_recoverable=true;
 printer_fw_poll();run_worker();
 CHECK(recover_calls==1 && usb_bytes==hp1020_len() && usb_printer_fw_bytes()==hp1020_len());
 CHECK(!strcmp(s_last_upload,"compat_ready") || !strcmp(s_last_upload,"ready"));
 // An unrecoverable failure is never retried and never resends a prefix.
 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,"MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;");
 pre_failures=3;ready_ports=3;
 stalls_remaining=1;stall_accept=1000;stall_marks_recoverable=false;
 printer_fw_poll();run_worker();
 CHECK(!recover_calls && usb_bytes==1000);
 CHECK(!strcmp(s_last_upload,"failed"));
 // Retries are bounded: a permanently stalled endpoint gives up after three.
 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);attach();device.pid=0x2b17;
 strcpy(device.device_id,"MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ACL;");
 pre_failures=3;ready_ports=3;
 stalls_remaining=10;stall_accept=0;stall_marks_recoverable=true;
 printer_fw_poll();run_worker();
 CHECK(recover_calls==3 && usb_bytes==0);
 CHECK(!strcmp(s_last_upload,"failed"));
 reset();
}

static void factory_wipe_tests(void) {
 reset();digest_mode=1;fixture_digest_pid=0x2b17;seed(0x2b17);
 pfw_bank_t bank;
 CHECK(select_bank(&slot,&bank) && bank.image);
 // Cannot claim while another owner or a queued manual download is active.
 atomic_store(&s_owner,PFW_USB);
 CHECK(!printer_fw_claim_wipe());
 atomic_store(&s_owner,PFW_IDLE);
 atomic_store(&s_manual_pending,true);
 CHECK(!printer_fw_claim_wipe() && atomic_load(&s_owner)==PFW_IDLE);
 atomic_store(&s_manual_pending,false);
 // Unclaimed erase must be refused without touching flash.
 size_t erases_before=erase_calls;
 CHECK(!printer_fw_erase_claimed() && erase_calls==erases_before);
 // Claim + full erase wipes all 512 KiB of prn_fw to 0xFF.
 CHECK(printer_fw_claim_wipe() && atomic_load(&s_owner)==PFW_FLASH);
 CHECK(printer_fw_erase_claimed());
 bool all_ff=true;
 for (size_t i=0;i<sizeof flash;i++) if (flash[i]!=0xff) { all_ff=false; break; }
 CHECK(all_ff && select_bank(&slot,&bank) && !bank.image && !bank.sequence);
 // Missing prn_fw partition succeeds cleanly without touching flash.
 partition_missing=true;
 erases_before=erase_calls;
 CHECK(printer_fw_erase_claimed() && erase_calls==erases_before);
 partition_missing=false;
 printer_fw_release_wipe();
 CHECK(atomic_load(&s_owner)==PFW_IDLE);
 reset();
}

int main(int argc,char **argv) { reset();policy_tests();stall_recovery_tests();factory_wipe_tests();fwver_gate_tests();format_gate_tests();digest_tests();http_tests();manual_safety_tests();coldboot_wait_and_readiness_tests();hp1020_coldboot_test();usb_tests();cache_only_tests();enrollment_tests();replacement_tests();if(argc==3)reviewed_file_test(argv[1],argv[2]);printf("printer firmware: %u checks, %u failures\n",checks,failures);return failures?1:0; }
