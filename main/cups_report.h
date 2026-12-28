#pragma once
// Only the whitelisted USB identity fields are included. No network name,
// serial number, filename, raw descriptor or control-plane permissions.
static int poll_body(char *body,size_t capacity,const usb_report_t *p,unsigned generation,
                     const char *hash,const char *boot,const char *version,unsigned uptime,
                     unsigned heap,int rssi,bool valid,bool remote){
 const bool mono=remote&&remote_mono(p);
 const char *driver=mono?"brother-mfc7470d":"";
 return snprintf(body,capacity,
  "{\"cupsFallback\":true,\"version\":\"%s\",\"uptime\":%u,\"heap\":%u,\"rssi\":%d,"
  "\"otaValid\":%s,\"allowOta\":false,\"allowProfile\":false,"
  "%s\"printer\":{\"vid\":%u,\"pid\":%u,\"mfg\":\"%s\",\"mdl\":\"%s\",\"cmd\":\"%s\",\"driver\":\"%s\",\"identity\":\"%s\"},"
  "\"print\":\"idle\",\"scan\":\"idle\",\"diagnostics\":{\"capacity\":0,\"overwritten\":0,\"claimed\":true,"
  "\"vid\":%u,\"pid\":%u,\"driver\":\"%s\",\"events\":[]},\"result\":null,\"scanner\":false,\"boot\":\"%s\",\"usbGeneration\":%u}",
  version,uptime,heap,rssi,valid?"true":"false",
  !remote?"":mono?"\"remotePrint\":\"mono\",":"\"remotePrint\":\"cups\",",
  p->vendor,p->product,p->id.make,p->id.model,p->id.commands,driver,
  hash,p->vendor,p->product,driver,boot,generation);
}
