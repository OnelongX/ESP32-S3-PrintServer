#include "printer_fw_policy.h"
#include <string.h>
#include <strings.h>
static const printer_fw_profile_t profiles[] = {
    {0x4117, 129143, "HP LaserJet 1018", {
        0x5a,0xea,0xca,0x1a,0xfb,0x6c,0x9e,0x0b,0xaa,0x8f,0x20,0xb7,0x0b,0x8b,0x5c,0x49,
        0x70,0x1b,0x6b,0x5a,0x97,0xf1,0x01,0x4a,0xd7,0x50,0x22,0x7d,0x71,0x54,0x8c,0xf6}},
    {0x2b17, 126151, "HP LaserJet 1020", {
        0xc1,0x4f,0xdf,0x0a,0xf8,0x4d,0x1d,0xf4,0x05,0x45,0xee,0xf7,0xc7,0xd4,0xe2,0xe0,
        0x7d,0xd5,0x8f,0xe9,0x33,0xe1,0x4c,0xc7,0xc2,0x96,0x97,0x20,0x9e,0x87,0xcd,0x01}}
};
const printer_fw_profile_t *printer_fw_profile(uint16_t vid, uint16_t pid)
{
    if (vid != 0x03f0) return NULL;
    for (size_t i=0; i<sizeof profiles/sizeof profiles[0]; i++)
        if (profiles[i].pid == pid) return &profiles[i];
    return NULL;
}
const printer_fw_profile_t *printer_fw_profile_by_sha(const uint8_t sha[32])
{
    for (size_t i=0; i<sizeof profiles/sizeof profiles[0]; i++)
        if (!memcmp(profiles[i].sha256, sha, 32)) return &profiles[i];
    return NULL;
}
bool printer_fw_decode_device_id(const uint8_t *data, size_t got, char *out, size_t cap)
{
    if (!data || !out || cap < 2 || got < 2) return false;
    size_t declared = ((size_t)data[0] << 8) | data[1];
    if (declared < 2 || declared > got) return false;
    size_t len = declared - 2;
    if (len >= cap || memchr(data + 2, 0, len)) return false;
    memcpy(out, data + 2, len);
    out[len] = 0;
    return true;
}


bool printer_fw_decode_hp_device_id(const uint8_t *data, size_t got, char *out, size_t cap)
{
    if (!data || !out || cap < 2 || got < 2) return false;
    size_t declared = ((size_t)data[0] << 8) | data[1];
    if (declared < 2 || declared > got || memchr(data + 2, 0, declared - 2)) return false;
    if (declared - 2 < cap) return printer_fw_decode_device_id(data, got, out, cap);

    // Reserve room for the first FWVER field even when it follows long metadata.
    const uint8_t *firmware = NULL;
    size_t firmware_len = 0;
    for (size_t pos = 2; pos < declared;) {
        size_t end = pos;
        while (end < declared && data[end] != ';') end++;
        size_t start = pos;
        while (start < end && (data[start] == ' ' || data[start] == '\t')) start++;
        if (!firmware && end - start >= 6 && !strncasecmp((const char *)data + start, "FWVER:", 6)) {
            firmware = data + start;
            firmware_len = end - start;
        }
        pos = end < declared ? end + 1 : end;
    }
    if (firmware_len && firmware_len + 2 > cap) return false;
    size_t reserved = firmware_len ? firmware_len + 1 : 0;
    size_t used = 0;
    for (size_t pos = 2; pos < declared;) {
        size_t end = pos;
        while (end < declared && data[end] != ';') end++;
        size_t start = pos;
        while (start < end && (data[start] == ' ' || data[start] == '\t')) start++;
        size_t length = end - start;
        bool is_firmware = length >= 6 && !strncasecmp((const char *)data + start, "FWVER:", 6);
        if (length && !is_firmware && used + length + 1 + reserved < cap) {
            memcpy(out + used, data + start, length);
            used += length;
            out[used++] = ';';
        }
        pos = end < declared ? end + 1 : end;
    }
    if (firmware) {
        memcpy(out + used, firmware, firmware_len);
        used += firmware_len;
        out[used++] = ';';
    }
    out[used] = 0;
    return used != 0;
}

static int hex(unsigned char c)
{
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
}
static bool decode(const char *s, size_t len, char *out, size_t cap)
{
    size_t n=0;
    for (size_t i=0;i<len;i++) {
        unsigned char c=(unsigned char)s[i];
        if (c=='%') {
            if (i+2>=len || hex(s[i+1])<0 || hex(s[i+2])<0) return false;
            c=(unsigned char)((hex(s[i+1])<<4)|hex(s[i+2])); i+=2;
        } else if (c=='+') c=' ';
        if (c<0x20 || c==0x7f || n+1>=cap) return false;
        out[n++]=(char)c;
    }
    if (!cap) return false;
    out[n]=0;
    return true;
}
int printer_fw_query(const char *path, const char *key, char *out, size_t cap)
{
    if (!path || !key || !out || !cap) return -1;
    out[0]=0;
    const char *q=strchr(path,'?');
    if (!q) return 0;
    bool found=false;
    for (q++;*q;) {
        size_t len=strcspn(q,"&#");
        const char *eq=memchr(q,'=',len);
        char k[64];
        if (!decode(q,eq?(size_t)(eq-q):len,k,sizeof k)) return -1;
        if (!strcmp(k,key)) {
            if (found || !eq || !decode(eq+1,len-(size_t)(eq+1-q),out,cap)) return -1;
            found=true;
        }
        q+=len;
        if (*q!='&') break;
        q++;
    }
    return found?1:0;
}
bool printer_fw_parse_pid(const char *path, uint16_t *pid)
{
    char s[5];
    if (!pid || printer_fw_query(path,"pid",s,sizeof s)!=1 || strlen(s)!=4) return false;
    uint16_t p=0;
    for (size_t i=0;i<4;i++) {
        int d=hex((unsigned char)s[i]);
        if (d<0) return false;
        p=(uint16_t)((p<<4)|d);
    }
    if (!printer_fw_profile(0x03f0,p)) return false;
    *pid=p;
    return true;
}
const char *printer_fw_payload_error(uint16_t vid, uint16_t pid, size_t length, const uint8_t digest[32])
{
    if (!pid) return "legacy wildcard firmware blocked; re-upload with an explicit model";
    const printer_fw_profile_t *p=printer_fw_profile(vid,pid);
    if (!p) return "firmware model not reviewed; automatic USB delivery blocked";
    if (length!=p->length) return "firmware length does not match selected model";
    if (!digest || memcmp(digest,p->sha256,32)) return "firmware SHA-256 not reviewed for selected model";
    return NULL;
}
