#include "printer_fw_policy.h"
#include <string.h>
#include <strings.h>
static const printer_fw_profile_t profiles[] = {
    {0x4117, 129143, "HP LaserJet 1018", {
        0x5a,0xea,0xca,0x1a,0xfb,0x6c,0x9e,0x0b,0xaa,0x8f,0x20,0xb7,0x0b,0x8b,0x5c,0x49,
        0x70,0x1b,0x6b,0x5a,0x97,0xf1,0x01,0x4a,0xd7,0x50,0x22,0x7d,0x71,0x54,0x8c,0xf6}, NULL},
    {0x2b17, 128999, "HP LaserJet 1020", {
        0x9a,0x6d,0x03,0xc8,0x58,0xd9,0xcf,0x64,0xba,0x86,0xfd,0xbe,0x6c,0xf0,0xbe,0xec,
        0x12,0x97,0xd2,0xe4,0x5e,0x60,0x61,0x62,0xb1,0x9f,0x38,0x57,0xef,0xae,0x4f,0xf4}, "20080222"}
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
    (void)length; (void)digest; // payload length and digest are no longer pinned
    // Only an explicit, known model is required; the payload bytes are not verified.
    return NULL;
}

int printer_fw_device_fwver(const char *device_id, char *out, size_t cap)
{
    if (out && cap) out[0] = 0;
    if (!device_id) return 0;
    int found = 0;
    for (const char *field = device_id; *field;) {
        while (*field == ' ' || *field == '\t') field++;
        const char *end = strchr(field, ';');
        size_t n = end ? (size_t)(end - field) : strlen(field);
        if (n >= 6 && !strncasecmp(field, "FWVER:", 6)) {
            if (found) return -1; // duplicated evidence is ambiguous
            size_t first = 6;
            while (first < n && (field[first] == ' ' || field[first] == '\t')) first++;
            while (n > first && (field[n-1] == ' ' || field[n-1] == '\t')) n--;
            for (size_t k = first; k < n; ++k) {
                unsigned char c = (unsigned char)field[k];
                if (c <= 0x20 || c >= 0x7f) return -1;
            }
            if (out && cap) {
                size_t len = n - first;
                if (len >= cap) return -1;
                memcpy(out, field + first, len);
                out[len] = 0;
            }
            found = 1;
        }
        if (!end) break;
        field = end + 1;
    }
    return found;
}

bool printer_fw_fwver_ok(uint16_t vid, uint16_t pid, const char *device_id)
{
    const printer_fw_profile_t *p = printer_fw_profile(vid, pid);
    if (!p || !p->fwver) return true; // no pinned runtime build for this model
    char reported[32];
    if (printer_fw_device_fwver(device_id, reported, sizeof reported) != 1) return false;
    return !strcmp(reported, p->fwver);
}
