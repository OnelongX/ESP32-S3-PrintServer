#pragma once
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
typedef struct {
 char make[48],model[80],commands[148];
 bool started;
} printer_id_t;
typedef struct {
 uint16_t vendor,product;
 int iface,proto,out,in;
 printer_id_t id;
 const char *stage;
} usb_report_t;
#include "drivers/registry.h"
static inline bool supported(const usb_report_t *d){
 return driver_for(d->vendor,d->product)!=DRIVER_NONE;
}
static inline bool local_encoder(const usb_report_t *d){
 const driver_entry_t *e=driver_lookup(driver_for(d->vendor,d->product));
 return e&&e->local_print;
}
static inline bool parse_id(printer_id_t *dst,const uint8_t *p,size_t len){
 *dst=(printer_id_t){0};
 if(len<3 || len>1024)return false;
 size_t declared=((unsigned)p[0]<<8)|p[1];
 if(declared<3)return false;
 if(declared<len && declared+2!=len)len=declared;
 char buf[1025]={0};
 for(size_t i=2;i<len;i++)buf[i-2]=(p[i]>=32&&p[i]<127)?p[i]:' ';
 char *save=NULL;
 for(char *a=strtok_r(buf,";",&save);a;a=strtok_r(NULL,";",&save)){
  char *v=strchr(a,':');
  if(!v)continue;
  *v++=0;
  while(*a==' ')a++;
  while(*v==' ')v++;
  if(!*v||strchr(v,':'))continue;
  char *target=NULL;size_t n=0;
  if(!strcasecmp(a,"MFG")||!strcasecmp(a,"MANUFACTURER")){target=dst->make;n=sizeof dst->make;}
  else if(!strcasecmp(a,"MDL")||!strcasecmp(a,"MODEL")){target=dst->model;n=sizeof dst->model;}
  else if(!strcasecmp(a,"CMD")||!strcasecmp(a,"COMMAND SET")){target=dst->commands;n=sizeof dst->commands;}
  else if(!strcasecmp(a,"FWVER"))dst->started=true;
  if(target){size_t count=strnlen(v,n-1);memcpy(target,v,count);target[count]=0;}
 }
 return dst->make[0]||dst->model[0]||dst->commands[0]||dst->started;
}
void get_report(usb_report_t *);
unsigned firmware_target(driver_id_t id);
bool hp_installed(driver_id_t);
bool hp_ram_only(const driver_entry_t *);
bool hp_any_installed(void);
bool hp_store(driver_id_t,const uint8_t *,size_t);
uint8_t *hp_copy(driver_id_t id,size_t size);
const char *hp_installed_key(void);
const char *hp_ram_key(void);
