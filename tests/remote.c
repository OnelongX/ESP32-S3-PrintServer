#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "../main/drivers/remote/target.h"
#include "../main/drivers/remote/remote_print.h"
#include "../main/cups_report.h"

typedef struct {size_t count;bool canceled;} sink_t;
static int output(void *ctx,const uint8_t *p,size_t n){
    sink_t *s=ctx;
    if(!s->count)assert(n>=9&&!memcmp(p,"\033%-12345X",9));
    s->count+=n;
    return 0;
}
static bool stop(void *ctx){return ((sink_t*)ctx)->canceled;}
int main(void){
    usb_report_t p={.vendor=0x04f9,.product=0x0271,.proto=2,.out=1,
                    .id={"Brother","MFC-7470D","PJL,PCL,PCLXL",false}};
    assert(remote_mono(&p)&&!local_encoder(&p));
    char body[1536];
    assert(poll_body(body,sizeof body,&p,1,"hash","boot","1.0.0",2,3,-20,true,false)>0);
    assert(!strstr(body,"remotePrint")&&!strstr(body,"brother-mfc7470d"));
    poll_body(body,sizeof body,&p,1,"hash","boot","1.0.0",2,3,-20,true,true);
    assert(strstr(body,"\"remotePrint\":\"mono\"")&&strstr(body,"brother-mfc7470d"));
    strcpy(p.id.commands,"PCLXLX");assert(!remote_mono(&p));
    strcpy(p.id.commands,"PCLXL");p.product++;assert(!remote_mono(&p));
    poll_body(body,sizeof body,&p,1,"hash","boot","1.0.0",2,3,-20,true,true);
    assert(strstr(body,"\"remotePrint\":\"cups\"")&&!strstr(body,"brother-mfc7470d"));
    sink_t s={0};
    printer_io_t io={.ctx=&s,.write=output};
    uint8_t *page=calloc(1,RP_PAGE),row[RP_WIDTH];
    assert(page&&!rp_valid_size(0)&&!rp_valid_size(RP_PAGE*4)&&rp_valid_size(RP_PAGE*3));
    assert(rp_render(&brother_7470d_driver,&io,page,RP_PAGE-1,row,stop)<0);
    s.canceled=true;
    assert(rp_render(&brother_7470d_driver,&io,page,RP_PAGE,row,stop)<0&&!s.count);
    s.canceled=false;
    assert(!rp_render(&brother_7470d_driver,&io,page,RP_PAGE,row,stop)&&s.count>100);
    free(page);
    puts("Remote model, report, size, cancellation and BR-Script memory sink OK");
}
