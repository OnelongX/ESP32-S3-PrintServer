#include "../main/identity.h"
#include <assert.h>
#include <stdio.h>
static bool read_fields(printer_id_t *id,const char *str){
 uint8_t b[1024]={0};size_t n=strlen(str)+2;
 assert(n<1024);b[0]=n>>8;b[1]=n;memcpy(b+2,str,n-2);
 return parse_id(id,b,n);
}
int main(void){
 printer_id_t id;
 assert(read_fields(&id,"MFG:HP;MDL:HP LaserJet 1020;CMD:ZJS;SN:secret;FWVER:2008;"));
 assert(id.started&&!strcmp(id.make,"HP")&&!strcmp(id.model,"HP LaserJet 1020")&&!strcmp(id.commands,"ZJS"));
 assert(read_fields(&id,"Manufacturer:Canon;Model:Test;COMMAND SET:CAPT;SERN:secret;"));
 assert(!id.started&&!strcmp(id.commands,"CAPT")&&!strcmp(id.model,"Test"));
 assert(!read_fields(&id,"SN:private;VSTATUS:something;"));
 assert(!read_fields(&id,"MODEL:one:SN:private;"));
 assert(!read_fields(&id,""));
 uint8_t all[1025];memset(all,255,sizeof all);
 for(size_t n=0;n<=sizeof all;n++)assert(!parse_id(&id,all,n));
 for(unsigned i=0;i<=65535;i++){
  driver_id_t want=DRIVER_NONE;
  if(i==0x2b17)want=DRIVER_HP1020;
  else if(i==0x4117)want=DRIVER_HP1018;
  else if(i==0x2c17||i==0x2d17||i==0x3017)want=DRIVER_HP1022;
  else if(i==0x1317)want=DRIVER_HP1005;
  else if(i==0x3d17)want=DRIVER_HPP1005;
  else if(i==0x3e17)want=DRIVER_HPP1006;
  else if(i==0x4817)want=DRIVER_HPP1007;
  else if(i==0x4917)want=DRIVER_HPP1008;
  else if(i==0x3f17)want=DRIVER_HPP1505;
  usb_report_t r={.vendor=0x03f0,.product=i};
  assert(local_encoder(&r)==(want==DRIVER_HP1018||want==DRIVER_HP1020||want==DRIVER_HP1022));
  assert(driver_for(0x03f0,i)==want);
  assert(driver_for(i,0x2b17)==(i==0x03f0?DRIVER_HP1020:DRIVER_NONE));
  assert(driver_for(i,0x4117)==(i==0x03f0?DRIVER_HP1018:DRIVER_NONE));
 }
 const driver_entry_t *e;
 e=driver_lookup(DRIVER_HP1018);
 assert(e&&e->needs_fw&&e->fw_bytes==129287&&!strcmp(e->fw_name,"hp_laserjet_1018.fw.gz")&&!strcmp(e->key,"hp1018"));
 e=driver_lookup(DRIVER_HP1020);
 assert(e&&e->needs_fw&&e->fw_bytes==128999&&!strcmp(e->fw_name,"hp_laserjet_1020.fw.gz")&&!strcmp(e->key,"hp1020"));
 e=driver_lookup(DRIVER_HP1022);
 assert(e&&!e->needs_fw&&!e->fw_bytes&&driver_from_key("hp1022")==e);
 assert(driver_from_key("hp1018")&&driver_from_key("hp1018")->id==DRIVER_HP1018);
 assert(!driver_from_key("")&&!driver_from_key("nope")&&!driver_lookup(DRIVER_NONE));
 puts("Device ID / unsupported model / firmware flag / bounds OK");
}
