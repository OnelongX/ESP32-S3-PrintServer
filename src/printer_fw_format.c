// HP GDI cold-boot payload envelope classification. Portable, no vendor bytes.
#include "printer_fw_format.h"
#include <string.h>

static const uint8_t pjl_magic[] = {0x1b, '%', '-', '1', '2', '3', '4', '5', 'X'};
static const uint8_t elf_magic[] = {0x7f, 'E', 'L', 'F'};
static const uint8_t beef_magic[] = {0xbe, 0xef};

static bool starts_with(const uint8_t *d, size_t len, const uint8_t *magic, size_t n)
{
    return len >= n && !memcmp(d, magic, n);
}

// The language statement always sits in the first PJL lines.
static bool window_contains(const uint8_t *d, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    size_t window = len < 128 ? len : 128;
    if (n > window) return false;
    for (size_t i = 0; i + n <= window; i++)
        if (!memcmp(d + i, needle, n)) return true;
    return false;
}

static bool all_digits(const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (d[i] < '0' || d[i] > '9') return false;
    return true;
}

printer_fw_format_t printer_fw_format_classify(const uint8_t *data, size_t len)
{
    if (!data || len < 2) return PFW_FMT_UNKNOWN;

    if (starts_with(data, len, pjl_magic, sizeof pjl_magic)) {
        if (window_contains(data, len, "@PJL ENTER LANGUAGE=ACL")) return PFW_FMT_ACL_PJL;
        if (window_contains(data, len, "@PJL ENTER LANGUAGE=")) return PFW_FMT_PJL_OTHER;
        return PFW_FMT_UNKNOWN;
    }
    if (starts_with(data, len, elf_magic, sizeof elf_magic)) return PFW_FMT_BARE_ELF;
    if (starts_with(data, len, beef_magic, sizeof beef_magic)) return PFW_FMT_BEEF;

    // HP raw images and Apple's intermediate .acl both open with a build date;
    // only the raw image carries a firmware body instead of an ELF header.
    if (len >= 12 && all_digits(data, 8))
        return !memcmp(data + 8, elf_magic, sizeof elf_magic) ? PFW_FMT_DATE_ELF : PFW_FMT_HP_RAW_IMAGE;

    if (len >= 4 && data[0] == 0x00 && data[1] == 0xac && data[2] == 0xc0 && data[3] == 0xde)
        return PFW_FMT_ARM2HPDL_WRAPPED;
    if (data[0] == 0x00 && data[1] == 0xac) return PFW_FMT_ARM2HPDL_WRAPPED;

    return PFW_FMT_UNKNOWN;
}

const char *printer_fw_format_name(printer_fw_format_t format)
{
    switch (format) {
    case PFW_FMT_ACL_PJL: return "ACL/PJL";
    case PFW_FMT_PJL_OTHER: return "PJL/other";
    case PFW_FMT_BARE_ELF: return "bare ELF";
    case PFW_FMT_BEEF: return "beef header";
    case PFW_FMT_DATE_ELF: return "date+ELF";
    case PFW_FMT_HP_RAW_IMAGE: return "HP raw image";
    case PFW_FMT_ARM2HPDL_WRAPPED: return "arm2hpdl wrapper";
    default: return "unknown";
    }
}

bool printer_fw_format_pushable(printer_fw_format_t format)
{
    return format == PFW_FMT_ACL_PJL;
}
