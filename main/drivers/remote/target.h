#pragma once
#include "../../identity.h"
// Match the same USB and IEEE 1284 identity as the cloud's local-drivers.js.
static inline bool remote_mono(const usb_report_t *p){
    if(p->vendor!=0x04f9||p->product!=0x0271||!p->out||
       (p->proto!=1&&p->proto!=2)||strcasecmp(p->id.make,"Brother"))return false;
    const char *m=p->id.model;
    if(!strncasecmp(m,"Brother ",8))m+=8;
    if(strcasecmp(m,"MFC-7470D")&&strcasecmp(m,"MFC-7470D series"))return false;
    const char *s=p->id.commands;
    while(*s){
        s+=strspn(s,", ");
        size_t n=strcspn(s,", ");
        if(n==5&&!strncasecmp(s,"PCLXL",5))return true;
        s+=n;
    }
    return false;
}
