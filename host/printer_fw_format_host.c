// Envelope classifier and pinned-build gate. Synthetic prefixes only, no vendor bytes.
#include "../src/printer_fw_format.h"
#include "../src/printer_fw_policy.h"
#include <stdio.h>
#include <string.h>
static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); } } while (0)
static void put(uint8_t *b, const char *s) { memcpy(b, s, strlen(s)); }
int main(void)
{
    uint8_t b[512];
    memset(b,0,sizeof b); put(b,"\x1b%-12345X@PJL ENTER LANGUAGE=ACL");
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_ACL_PJL);
    CHECK(printer_fw_format_pushable(printer_fw_format_classify(b,64)));
    memset(b,0,sizeof b); put(b,"\x1b%-12345X@PJL ENTER LANGUAGE=PCL");
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_PJL_OTHER);
    memset(b,0,sizeof b); b[0]=0x7f; put(b+1,"ELF");
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_BARE_ELF);
    memset(b,0,sizeof b); b[0]=0xbe; b[1]=0xef;
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_BEEF);
    memset(b,0,sizeof b); put(b,"20080822"); b[8]=0x7f; put(b+9,"ELF");
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_DATE_ELF);
    memset(b,0,sizeof b); put(b,"20080822"); b[8]=0x11;
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_HP_RAW_IMAGE);
    memset(b,0,sizeof b); b[0]=0x00; b[1]=0xac; b[2]=0xc0; b[3]=0xde;
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_ARM2HPDL_WRAPPED);
    memset(b,0,sizeof b); b[0]=0x00; b[1]=0xac;
    CHECK(printer_fw_format_classify(b,64)==PFW_FMT_ARM2HPDL_WRAPPED);
    CHECK(printer_fw_format_classify(b,1)==PFW_FMT_UNKNOWN);
    CHECK(printer_fw_format_classify(NULL,0)==PFW_FMT_UNKNOWN);
    CHECK(!printer_fw_format_pushable(PFW_FMT_PJL_OTHER) && !printer_fw_format_pushable(PFW_FMT_BARE_ELF) &&
          !printer_fw_format_pushable(PFW_FMT_BEEF) && !printer_fw_format_pushable(PFW_FMT_DATE_ELF) &&
          !printer_fw_format_pushable(PFW_FMT_HP_RAW_IMAGE) && !printer_fw_format_pushable(PFW_FMT_ARM2HPDL_WRAPPED) &&
          !printer_fw_format_pushable(PFW_FMT_UNKNOWN));

    const printer_fw_profile_t *p1020=printer_fw_profile(0x03f0,0x2b17);
    const printer_fw_profile_t *p1018=printer_fw_profile(0x03f0,0x4117);
    CHECK(p1020 && p1020->length==128999 && p1020->fwver && !strcmp(p1020->fwver,"20080222"));
    CHECK(p1018 && p1018->length==129143 && !p1018->fwver);
    CHECK(!printer_fw_payload_error(0x03f0,p1020->pid,p1020->length,p1020->sha256));CHECK(!printer_fw_payload_error(0x03f0,p1020->pid,p1018->length,p1020->sha256));CHECK(!printer_fw_payload_error(0x03f0,p1018->pid,1,p1020->sha256));CHECK(!printer_fw_payload_error(0x03f0,p1020->pid,p1020->length,NULL));CHECK(!printer_fw_payload_error(0x03f0,0x4817,p1020->length,p1020->sha256));CHECK(printer_fw_payload_error(0x03f0,0,p1020->length,p1020->sha256));CHECK(printer_fw_payload_error(0x03f0,0x0517,p1020->length,p1020->sha256)); /* payload length and digest are no longer pinned; an explicit known model still is */
    CHECK(!printer_fw_payload_error(0x03f0,p1018->pid,p1018->length,p1018->sha256));

    char v[32];
    CHECK(printer_fw_device_fwver("MFG:HP;MDL:HP LaserJet 1020;CMD:ACL;FWVER:20080222;",v,sizeof v)==1);
    CHECK(!strcmp(v,"20080222"));
    CHECK(printer_fw_device_fwver("MFG:HP;MDL:HP LaserJet 1020;",v,sizeof v)==0);
    CHECK(printer_fw_device_fwver("MFG:HP;FWVER:20041129;",v,sizeof v)==1 && !strcmp(v,"20041129"));
    CHECK(printer_fw_device_fwver("MFG:HP;FWVER:1;FWVER:2;",v,sizeof v)==-1);
    CHECK(printer_fw_device_fwver("MFG:HP;FWVER: ;",v,sizeof v)==1 && !v[0]);
    CHECK(printer_fw_device_fwver("MFG:HP;FWVER:20080222",v,sizeof v)==1 && !strcmp(v,"20080222"));
    CHECK(printer_fw_fwver_ok(0x03f0,0x2b17,"MFG:HP;FWVER:20080222;"));
    CHECK(!printer_fw_fwver_ok(0x03f0,0x2b17,"MFG:HP;FWVER:20041129;"));
    CHECK(!printer_fw_fwver_ok(0x03f0,0x2b17,"MFG:HP;"));
    CHECK(printer_fw_fwver_ok(0x03f0,0x4117,"MFG:HP;FWVER:1;"));
    CHECK(printer_fw_fwver_ok(0x03f0,0x4117,"MFG:HP;"));
    printf("printer firmware format: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
