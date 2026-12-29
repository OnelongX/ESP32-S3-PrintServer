#include "../src/printer_fw_manifest.h"
#include <stdio.h>
#include <string.h>
static unsigned failed;
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); ++failed; } } while (0)
int main(void)
{
    const printer_fw_profile_t *p=printer_fw_profile(0x03f0,0x2b17);
    static const char good[]="{\"schema\":1,\"revision\":3,\"not_before\":1770000000,\"expires_at\":1770600000,\"vid\":\"03f0\",\"pid\":\"2b17\",\"artifact\":null}";
    printer_fw_manifest_t m;
    CHECK(printer_fw_manifest_payload(good,strlen(good),p,1770000000,&m));
    CHECK(!m.url[0] && m.revision==3 && m.expires==1770600000);
    CHECK(!printer_fw_manifest_payload(good,strlen(good),p,1770600000,&m));
    CHECK(!printer_fw_manifest_payload(good,strlen(good),p,1769999999,&m));
    CHECK(!printer_fw_manifest_payload(good,strlen(good),printer_fw_profile(0x03f0,0x4117),1770000000,&m));
    CHECK(!printer_fw_manifest_payload(good,strlen(good)-1,p,1770000000,&m));
    CHECK(!printer_fw_manifest_payload(good,sizeof good,p,1770000000,&m));
    char doc[1024],hash[65],url[128],api_url[128],public_url[128];
    for(size_t i=0;i<32;i++) snprintf(hash+2*i,3,"%02x",p->sha256[i]);
    snprintf(url,sizeof url,"https://oneprint.cloud/api/v1/device/firmware/v1/%s.dl",hash);
    snprintf(public_url,sizeof public_url,"https://oneprint.cloud/firmware/v1/%s.dl",hash);
    snprintf(api_url,sizeof api_url,"https://api.oneprint.cloud/api/v1/device/firmware/v1/%s.dl",hash);
    for (unsigned i=0;i<9;i++) {
        const char *alt=i==1?"https://evil.test/x":i==2?"http://oneprint.cloud/x":i==3?"https://oneprint.cloud/firmware/v1/../evil":i==7?public_url:i==8?api_url:url;
        snprintf(doc,sizeof doc,"{\"artifact\":{\"url\":\"%s\",\"size\":%zu,\"sha256\":\"%s\"%s},%s",alt,
            p->length+(i==4),i==5?"deadcafe":hash,i==6?",\"size\":1":"",good+1);
        char *duplicate=strstr(doc,",\"artifact\":null");
        CHECK(duplicate!=NULL);
        CHECK(!printer_fw_manifest_payload(doc,strlen(doc),p,1770000000,&m));
        *duplicate++='}'; *duplicate=0;
        CHECK(printer_fw_manifest_payload(doc,strlen(doc),p,1770000000,&m)==(i==0 || i==8));
        if (!i || i==8) CHECK(!strcmp(m.url,api_url));
    }
    printf("adapter schema: %u failures\n",failed);
    return failed?1:0;
}
