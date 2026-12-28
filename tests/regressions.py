"""Exercise the real installer and the embedded decision paths without a board."""
import contextlib, hashlib, io, pathlib, runpy, shutil, subprocess, sys, tempfile
from unittest.mock import patch

root=pathlib.Path(__file__).resolve().parents[1]
def installer(d,answers,expected,raw=None):
    images=d/'images'
    images.mkdir(exist_ok=True)
    (d/'tools').mkdir(exist_ok=True)
    entry=shutil.copy(root/'tools/install.py',d/'tools')
    sums=[]
    for image in ['bootloader.bin','partition-table.bin','app.bin','ota_data_initial.bin']:
        (images/image).write_bytes(image.encode())
        sums.append(hashlib.sha256(image.encode()).hexdigest()+'  images/'+image)
    (d/'SHA256SUMS').write_text('\n'.join(sums))
    log=[]
    def command(args,**kw):
        op=args[args.index('--baud')+2]
        log.append(op)
        if op=='flash_id':return 'ESP32-S3 Detected flash size: 16MB'
        if op=='write_flash' and '0x410000' in args:
            assert pathlib.Path(args[-1]).stat().st_size==128999
    def download(*args,**kw):
        log.append('download')
        if raw is None:raise OSError('offline')
        return io.BytesIO(raw)
    with patch.object(sys,'argv',[entry,'--port','fake','--mode','new','--driver','hp1020']), \
         patch('builtins.input',side_effect=answers),patch('urllib.request.urlopen',download), \
         patch('subprocess.run',command),patch('subprocess.check_output',command),contextlib.redirect_stdout(io.StringIO()):
        try:runpy.run_path(entry,run_name='__main__')
        except SystemExit:
            assert 'write_flash' not in expected
    assert log==expected,(log,expected)

def part(name,a,b):
    s=(root/'main'/name).read_text(encoding='utf-8')
    start=s.index(a)
    return s[start:s.index(b,start)]
def usb_pipeline(d):
    # Use the real queue and bulk transfer loops against a deterministic host.
    source=r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdatomic.h>
#define pdTRUE 1
#define pdMS_TO_TICKS(v) (v)
#define ESP_OK 0
#define USB_TRANSFER_STATUS_COMPLETED 0
static int64_t clock_us;
static int64_t esp_timer_get_time(void){return clock_us;}
static int queue=1,cl,ep=1;
static bool pending,second_pending,done,removed;
static atomic_uint usb_epoch=1;
enum {READY,SENT,PRINT,FAIL};
static atomic_int submitted,state=READY;
typedef struct { uint8_t data_buffer[4096];int status,num_bytes,actual_num_bytes,bEndpointAddress; } usb_transfer_t;
static usb_transfer_t buffers[2],*x=buffers,*second=buffers+1;
static void stage(const char *s){assert(s);}
static bool printer_hd(void){return true;}
static void vTaskDelay(int delay);
""" + part('printer.c','typedef struct { uint8_t *p;', '#define RECENT_WEB') + r"""
static page_t list[2];
static int len,peak,queued,fault,bytes;
static int xQueueSend(int q,page_t *pg,int ticks){
 assert(q==1&&ticks>=0);
 if(len==2)return 0;
 list[len++]=*pg;return pdTRUE;
}
static int usb_host_transfer_submit(usb_transfer_t *t){
 assert(t->bEndpointAddress==1);
 assert(!(t==x?pending:second_pending));
 for(int i=0;i<t->num_bytes;i++)assert(t->data_buffer[i]==(uint8_t)(bytes+i));
 bytes+=t->num_bytes;
 queued++;
 if(queued>peak)peak=queued;
 return ESP_OK;
}
""" + part('printer.c','static atomic_uint native_epoch','unsigned submit_web_page') + \
    part('printer.c','static void complete','static bool transfer(') + r"""
static bool sendbytes(const uint8_t *p,size_t n){assert(p&&n);bytes+=n;return true;}
static void usb_host_client_handle_events(int who,int ticks){
 assert(who==cl&&ticks>0);
 clock_us+=1000;
 if(fault==3){removed=true;usb_epoch++;return;}
 usb_transfer_t *t=pending?x:second;
 t->actual_num_bytes=t->num_bytes-(fault==1);
 t->status=fault==2;
 complete(t);queued--;
 if(fault==4&&second_pending){second->status=1;complete(second);queued--;}
}
""" + part('printer.c','static bool send_page','static bool remote_stop') + r"""
static void vTaskDelay(int delay){
 assert(delay&&len);
 page_t pg=list[0];list[0]=list[1];len--;
 native_consume(&pg,pg.generation==usb_epoch);
}
static void push(int n){
 uint8_t *p=malloc(n);
 for(int i=0;i<n;i++)p[i]=(uint8_t)i;
 assert(native_submit(p,n));
}
int main(void){
 int tx,wait;
 assert(!native_begin(2)&&native_begin(1));
 assert(!native_begin(1)&&!enqueue(NULL,0,7,false,1));
 push(8192);push(12289);
 assert(outstanding==2&&state==PRINT);
 assert(native_end(&tx,&wait)&&peak==2&&bytes==20481&&tx==6&&wait==6);
 assert(submitted==2&&state==SENT&&!outstanding);
 assert(native_begin(1));push(32);push(64);native_cancel();
 assert(!native_end(&tx,&wait)&&submitted==2&&!len);
 assert(native_begin(1));push(30);usb_epoch++;state=READY;
 assert(!native_end(&tx,&wait)&&submitted==2&&state==READY);
 assert(!enqueue(NULL,0,7,true,1));
 second=NULL;
 assert(native_begin(2));push(5000);
 assert(native_end(&tx,&wait)&&submitted==3);
 second=buffers+1;
 for(fault=1;fault<=4;fault++){
  pending=second_pending=removed=false;bytes=queued=0;state=READY;
  assert(native_begin(usb_epoch));push(16384);push(10);
  assert(!native_end(&tx,&wait)&&state==FAIL&&submitted==3&&!outstanding);
  assert(bytes==8192);
 }
 return 0;
}
"""
    exe=d/'usb_pipeline'
    subprocess.run([shutil.which('cc') or 'gcc','-Wall','-Wextra','-Werror','-std=c11','-x','c','-','-o',str(exe)],input=source,text=True,check=True)
    subprocess.run([str(exe)],check=True,timeout=10)
    print('USB double buffering, short write, stall, disconnect, fallback and cancellation OK')

def remote_protocol(d):
    # Run the firmware dispatcher with an in-memory transport and USB sink.
    code=r"""
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include "main/drivers/remote/remote_print.h"
typedef struct {int unused;} cloud_status_t;
static const char boot_id[]="0123456789abcdef0123456789abcdef";
static atomic_bool working;
static int mode,starts,submitted,fetches,receipt;
static bool remote_allowed(unsigned rev){return rev==1&&mode!=5;}
static bool eligible(unsigned gen){return gen==7&&mode!=6;}
static bool maintenance_begin(void){return true;}
static void maintenance_end(void){}
#define heap_caps_malloc(n,caps) malloc(n)
static bool digest(const void *data,size_t n,uint8_t out[32]){
 assert(data&&n);memset(out,mode==1?1:0,32);return true;
}
static int exchange(const char *path,const char *body,const char *auth,char *out,size_t cap,cloud_status_t *d){
 assert(!strcmp(path,"remote")&&!auth&&d&&strstr(body,"\"generation\":7"));
 if(strstr(body,"\"fetch\"")){
  ++fetches;memset(out,0,cap);return 200;
 }
 assert(cap==3);strcpy(out,"OK");
 if(strstr(body,"\"start\"")){
  ++starts;
  if(mode==2)return 409;
  if(mode==3)strcpy(out,"NO");
  if(mode==7)mode=6;
 }else if(strstr(body,"\"sent\""))receipt=1;
 else if(strstr(body,"\"failed\""))receipt=2;
 else if(strstr(body,"\"uncertain\""))receipt=3;
 else abort();
 return 200;
}
static unsigned submit_cloud(uint8_t *p,size_t n,unsigned gen,unsigned rev,bool mono){
 assert(starts==1&&eligible(gen)&&remote_allowed(rev)&&n==(mono?RP_PAGE:100));
 free(p);++submitted;return 42;
}
static bool wait_usb(unsigned t){assert(t==42);return mode!=4;}
""" +part('cups.c','static void erase','static bool digest')+part('cups.c','static bool unhex','static bool save')+part('cups.c','static bool uuid','static bool registration_reply')+part('remote_jobs.h','static bool remote_request','static void remote_invite')+r"""
static void run(int m,int gen,const char *format,bool mono,int count,int result){
 char cmd[200];
 snprintf(cmd,sizeof cmd,"12345678-1234-1234-1234-123456789abc %064d %u %d %s",0,mono?(unsigned)RP_PAGE:100,gen,format);
 mode=m;starts=submitted=fetches=receipt=0;
 remote_job(cmd,7,1,mono);
 assert(!working&&submitted==count&&receipt==result&&fetches==(result!=0));
 if(m==1)assert(!starts);
}
int main(void){
 run(0,7,"mono",true,1,1);
 run(0,7,"cups",false,1,1);
 run(0,8,"mono",true,0,0);
 run(0,7,"mono",false,0,0);
 run(0,7,"cups",true,0,0);
 run(0,7,"mono extra",true,0,0);
 run(1,7,"mono",true,0,2);
 run(2,7,"mono",true,0,2);
 run(3,7,"mono",true,0,2);
 run(4,7,"mono",true,1,3);
 run(5,7,"mono",true,0,0);
 run(6,7,"mono",true,0,0);
 run(7,7,"mono",true,0,2);
 puts("Remote dispatch, consent, digest rejection, USB generation, start and receipts OK");
}
"""
    subprocess.run([shutil.which('cc') or 'gcc','-std=c11','-I',str(root),'-x','c','-','-o',str(d/'remote')],text=True,input=code,check=True)
    subprocess.run([str(d/'remote')],check=True)

def host(d):
    code=r"""
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include "main/drivers/registry.h"
enum{FAIL,WRONG,NEED_DATA,READY};
int64_t esp_timer_get_time(void){static int64_t t;t+=50000000;return t;}
bool removed;int cl,writes,live,fail_alloc,fail_write;
int identify(void){return 1;}
void usb_host_client_handle_events(int c,int t){}
void stage(const char *s){}
const char *fw_stage(int i){return "";}
bool sendbytes(const uint8_t *p,int k){writes++;return true;}
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
#define MALLOC_CAP_SPIRAM 0
typedef struct {size_t size;} esp_partition_t;
static esp_partition_t memory={131072};
static const esp_partition_t *slot(void){return &memory;}
static _Atomic(driver_id_t) cached_id,ram_id;
static uint8_t *cached,*ram_image;
static bool valid(driver_id_t id,const uint8_t *b,size_t n){return driver_lookup(id)->fw_bytes==n;}
static bool write_slot(const esp_partition_t *p,const uint8_t *b,size_t n){
 assert(n<=p->size);
 if(fail_write){fail_write--;return false;}return true;
}
void *heap_caps_malloc(size_t n,int flags){
 if(fail_alloc)return NULL;
 live++;return malloc(n);
}
void release(void *p){if(p)live--;free(p);}
#define free release
""" +part('drivers/hp1020/storage.c','uint8_t *hp_copy','static bool write_slot')+part('drivers/hp1020/storage.c','bool hp_ram_only','const char *hp_installed_key')+part('printer.c','static int prepare','static int init_device')+r"""
static const char *hp_installed_key(void){
 const driver_entry_t *e=driver_lookup(cached_id);
 return e?e->key:"";
}
static driver_id_t connected=DRIVER_HP1020;
static unsigned epoch=1;
typedef struct{uint16_t vendor,product;} usb_report_t;
static unsigned firmware_target(driver_id_t id){return id==connected?epoch:0;}
static void get_report(usb_report_t *p){p->vendor=0x03f0;p->product=connected==DRIVER_HP1020?0x2b17:connected==DRIVER_HP1018?0x4117:0;}
""" +part('network.h','static char auto_key','static void auto_loop')+r"""
int main(void){
 static uint8_t a[128999]={1},b[129287]={2};
 assert(prepare(1,DRIVER_HP1020)==READY&&!writes);
 assert(prepare(0,DRIVER_HP1020)==NEED_DATA);
 assert(prepare(0,DRIVER_HP1022)==READY&&!writes);
 assert(prepare(-1,DRIVER_HP1020)==FAIL);
 auto_worker=true;
 auto_sync();assert(auto_state==1&&!strcmp(auto_key,"hp1020"));
 unsigned stale=auto_generation;
 auto_sync();assert(stale==auto_generation);
 assert(!auto_set("hp1018"));
 auto_fails=2;
 assert(auto_set("")&&auto_state==0&&!auto_fails);
 auto_sync();assert(auto_state==0);
 epoch++;auto_sync();assert(auto_state==1);
 auto_state=2;epoch++;
 assert(!driver_commit(auto_generation,DRIVER_HP1020,a,sizeof a));
 connected=DRIVER_NONE;auto_sync();assert(auto_state==0);
 connected=DRIVER_HP1018;epoch++;auto_sync();assert(auto_state==1);auto_state=2;
 assert(!driver_commit(stale,DRIVER_HP1020,a,sizeof a));
 assert(driver_commit(auto_generation,DRIVER_HP1018,b,sizeof b));
 assert(hp_store(DRIVER_HP1020,a,sizeof a));
 assert(prepare(1,DRIVER_HP1020)==READY&&!writes);
 assert(prepare(0,DRIVER_HP1020)==READY&&writes==1);
 fail_alloc=1;assert(!hp_store(DRIVER_HP1018,b,sizeof b));fail_alloc=0;
 assert(hp_installed(DRIVER_HP1020));
 fail_write=1;assert(!hp_store(DRIVER_HP1018,b,sizeof b)&&hp_installed(DRIVER_HP1020));
 for(int i=0;i<100;i++){
  uint8_t *p=hp_copy(DRIVER_HP1020,sizeof a);
  assert(p&&hp_store(DRIVER_HP1018,b,sizeof b)&&*p==1);
  assert(!hp_copy(DRIVER_HP1020,sizeof a));
  free(p);
  assert(hp_store(DRIVER_HP1020,a,sizeof a)&&live==1);
 }
 static uint8_t large[248683];
 for(unsigned i=0;i<DRIVER_COUNT;i++){
  const driver_entry_t *e=&driver_table[i];
  if(e->local_print)continue;
  assert(prepare(0,e->id)==NEED_DATA);
  int before=writes;
  assert(!hp_store(e->id,large,e->fw_bytes-1));
  assert(hp_store(e->id,large,e->fw_bytes));
  assert(prepare(0,e->id)==WRONG&&writes==before+1);
  assert(prepare(1,e->id)==WRONG&&writes==before+1);
 }
 fail_write=1;
 assert(!hp_store(DRIVER_HP1020,a,sizeof a)&&hp_installed(DRIVER_HPP1505));
 assert(hp_installed(DRIVER_HP1005)&&hp_installed(DRIVER_HPP1505));
 connected=DRIVER_NONE;auto_set(NULL);auto_sync();
 const driver_entry_t *p=driver_from_key("hpp1005");
 assert(!preload_set(driver_from_key("hp1022"),"empty"));
 assert(!preload_set(p,"empty"));
 assert(preload_set(p,"hpp1505"));
 unsigned canceled=auto_generation;
 auto_sync();assert(auto_state==1&&prefetch);
 auto_state=2;auto_set(NULL);
 assert(!driver_commit(canceled,p->id,large,p->fw_bytes));
 assert(preload_set(p,"hpp1505"));
 auto_state=2;int before=writes;
 assert(!driver_commit(auto_generation,DRIVER_HPP1007,large,p->fw_bytes));
 assert(driver_commit(auto_generation,p->id,large,p->fw_bytes));
 assert(hp_installed(DRIVER_HP1005)&&hp_installed(p->id)&&!hp_installed(DRIVER_HPP1505));
 assert(writes==before&&!hp_copy(DRIVER_HPP1007,p->fw_bytes));
 assert(prepare(0,p->id)==WRONG&&writes==before+1);
 auto_state=3;auto_sync();
 assert(preload_set(driver_from_key("hp1018"),"hp1005"));
 auto_state=2;connected=DRIVER_HP1020;epoch++;
 assert(!driver_commit(auto_generation,DRIVER_HP1018,b,sizeof b));
 auto_sync();assert(!prefetch&&auto_state==1&&!strcmp(auto_key,"hp1020"));
 connected=DRIVER_NONE;auto_sync();
 assert(preload_set(driver_from_key("hp1018"),"hp1005"));
 auto_state=2;assert(driver_commit(auto_generation,DRIVER_HP1018,b,sizeof b));
 assert(hp_installed(p->id)&&hp_installed(DRIVER_HP1018)&&writes==before+1);
 assert(prepare(0,DRIVER_HP1018)==READY&&writes==before+2);
 free(cached);free(ram_image);assert(!live);
 return 0;
}
"""
    subprocess.run([shutil.which('cc') or 'gcc','-std=c11','-I',str(root),'-x','c','-','-o',str(d/'logic')],text=True,input=code,check=True)
    subprocess.run([str(d/'logic')],check=True)
with tempfile.TemporaryDirectory() as temp:
    d=pathlib.Path(temp)
    base=['flash_id','download']
    flash=['erase_flash','write_flash']
    installer(d,['ERASE','AGREE',''],base)
    installer(d,['ERASE','AGREE',''],base,b'not gzip')
    installer(d,['ERASE','AGREE','SKIP'],base+flash)
    installer(d,['ERASE',''],['flash_id']+flash)
    installer(d,[''],['flash_id'])
    if len(sys.argv)>1:installer(d,['ERASE','AGREE'],base+flash,pathlib.Path(sys.argv[1]).read_bytes())
    host(d)
    remote_protocol(d)
    usb_pipeline(d)
    print('Offline install, opt-out, stale commits, warm/cold start and 200 model changes OK')
