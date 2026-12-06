#include "printer_fw_policy.h"

#include <ctype.h>

static const printer_fw_model_t s_models[] = {
    {0x2b17, "LaserJet 1020"}, {0x4117, "LaserJet 1018"}, {0x0517, "LaserJet 1000"},
    {0x1317, "LaserJet 1005"}, {0x3d17, "LaserJet P1005"}, {0x3e17, "LaserJet P1006"},
    {0x3f17, "LaserJet P1505"}, {0x4017, "LaserJet P1505n"}, {0x4817, "LaserJet P1007"},
    {0x4917, "LaserJet P1008"},
};

const printer_fw_model_t *printer_fw_models(size_t *count)
{
    *count = sizeof(s_models) / sizeof(s_models[0]);
    return s_models;
}

bool printer_fw_model_supported(uint16_t vid, uint16_t pid)
{
    if (vid != PFW_HP_VID) return false;
    for (size_t i = 0; i < sizeof(s_models) / sizeof(s_models[0]); ++i)
        if (s_models[i].pid == pid) return true;
    return false;
}

bool printer_fw_parse_pid(const char *hex, uint16_t *pid)
{
    if (!hex || !pid) return false;
    uint16_t value = 0;
    for (size_t i = 0; i < 4; ++i) {
        int c = tolower((unsigned char)hex[i]);
        if (c >= '0' && c <= '9') c -= '0';
        else if (c >= 'a' && c <= 'f') c = c - 'a' + 10;
        else return false;
        value = (uint16_t)((value << 4) | c);
    }
    if (hex[4] || !printer_fw_model_supported(PFW_HP_VID, value)) return false;
    *pid = value;
    return true;
}

bool printer_fw_has_version(const char *device_id)
{
    const char key[] = "fwver:";
    for (const char *p = device_id; p && *p;) {
        while (isspace((unsigned char)*p)) ++p;
        size_t i = 0;
        while (key[i] && tolower((unsigned char)p[i]) == key[i]) ++i;
        if (!key[i]) {
            const char *value = p + i;
            while (isspace((unsigned char)*value)) ++value;
            if (*value && *value != ';') return true;
        }
        while (*p && *p != ';') ++p;
        if (*p) ++p;
    }
    return false;
}

bool printer_fw_binding_matches(uint16_t stored_vid, uint16_t stored_pid, uint16_t usb_vid, uint16_t usb_pid)
{
    return stored_vid == usb_vid && stored_pid == usb_pid && printer_fw_model_supported(usb_vid, usb_pid);
}
