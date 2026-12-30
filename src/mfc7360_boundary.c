/* Bounded framing for the OnePrint and reference brlaser HBP streams.
 * Unknown syntax is not resynchronized or treated as a handoff point. */
#include "mfc7360_boundary.h"

#include <stdbool.h>
#include <string.h>

enum {
    WAKE, UEL, PJL, PCL, RASTER_START, BAND_HEADER, BAND_DATA, FORM_FEED, BETWEEN_PAGES,
    FOOTER_UEL, FOOTER_LF, ENDED, UNKNOWN,
};

static const char uel[] = "\033%-12345X";
static const char raster[] = "\033*b1030m";

static bool named_line(const char *line, const char *prefix, const char **name, size_t *len)
{
    size_t n = strlen(prefix);
    if (strncmp(line, prefix, n)) return false;
    const char *start = line + n, *end = strchr(start, '"');
    if (!end || end[1] || end == start || end - start > 80) return false;
    *name = start;
    *len = (size_t)(end - start);
    return true;
}

static bool bounded_decimal(const char *s, bool negative, size_t max_digits)
{
    if (negative && *s == '-') ++s;
    size_t n = strspn(s, "0123456789");
    return n && n <= max_digits && !s[n];
}

static bool setting(const char *s)
{
    static const char *const exact[] = {
        "RAS1200MODE = TRUE", "RAS1200MODE = FALSE", "RAS1200MODE = OFF",
        "PAPERFEEDSPEED = FULL", "PAPERFEEDSPEED = HALF",
        "ECONOMODE = ON", "ECONOMODE = OFF", "SOURCETRAY = AUTO",
        "MEDIATYPE = PLAIN", "MEDIATYPE = REGULAR", "PAPER = A4", "PAPER = LETTER",
        "PAGEPROTECT = AUTO", "ORIENTATION = PORTRAIT",
    };
    for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); ++i)
        if (!strcmp(s, exact[i])) return true;
    static const char *const suffix[] = {"RESOLUTION = ", "DENSITY=", "DEVBIASADJUST="};
    for (size_t i = 0; i < sizeof(suffix) / sizeof(suffix[0]); ++i) {
        size_t n = strlen(suffix[i]);
        if (!strncmp(s, suffix[i], n)) return bounded_decimal(s + n, i != 0, i == 0 ? 4 : 2);
    }
    return false;
}

static bool pjl_line(mfc7360_boundary_t *b)
{
    const char *name, *s = b->line;
    size_t len;
    if (!strcmp(s, "@PJL")) return true;
    if (!b->name[0]) {
        if (!named_line(s, "@PJL JOB NAME=\"", &name, &len)) return false;
        memcpy(b->name, name, len);
        b->name[len] = '\0';
    } else if (named_line(s, "@PJL EOJ NAME=\"", &name, &len)) {
        if (!b->pages_seen || strlen(b->name) != len || memcmp(b->name, name, len)) return false;
        b->state = FOOTER_UEL;
        b->pos = 0;
    } else if (!strcmp(s, "@PJL ENTER LANGUAGE = PCL")) {
        b->state = PCL;
        b->pcl_step = b->pos = b->digits = 0;
    } else if (strncmp(s, "@PJL SET ", 9) || !setting(s + 9)) {
        return false;
    }
    return true;
}

static bool pcl_prefix_digits(mfc7360_boundary_t *b, uint8_t c, const char *prefix, char end_ch)
{
    if (prefix[b->pos]) {
        if (c != (uint8_t)prefix[b->pos]) return false;
        ++b->pos;
        return true;
    }
    if (c >= '0' && c <= '9')
        return ++b->digits <= 4;
    if (!b->digits || c != (uint8_t)end_ch)
        return false;
    b->pos = b->digits = 0;
    return true;
}

static bool pcl_setup(mfc7360_boundary_t *b, uint8_t c)
{
    switch (b->pcl_step) {
    case 0: /* \033E */
        if (c != (uint8_t)(b->pos == 0 ? '\033' : 'E')) return false;
        if (++b->pos == 2) {
            b->pcl_step = 1;
            b->pos = b->digits = b->value = 0;
        }
        return true;
    case 1: /* \033& then 'u' (rawtobr3 2010) or 'l' (legacy &l<n>X or rawtobr3 2014 &l4096a...) */
        if (b->pos == 0) { if (c != '\033') return false; b->pos = 1; return true; }
        if (b->pos == 1) { if (c != '&') return false; b->pos = 2; return true; }
        if (c == 'u') {
            b->rawtobr3 = 1;
            b->pcl_step = 4;
            b->pos = 3; /* "\033&u" already matched */
            b->digits = 0;
            return true;
        }
        if (c == 'l') {
            b->pcl_step = 2;
            b->pos = b->digits = b->value = 0;
            return true;
        }
        return false;
    case 2: /* after \033&l: <1..4 digits>X (legacy) or 4096a (rawtobr3 2014) */
        if (c >= '0' && c <= '9') {
            if (++b->digits > 4) return false;
            b->value = b->value * 10 + (c - '0');
            return true;
        }
        if (c == 'X' && b->digits) {
            b->rawtobr3 = 0;
            b->pcl_step = 4;
            b->pos = b->digits = b->value = 0;
            return true;
        }
        if (c == 'a' && b->digits == 4 && b->value == 4096) {
            b->rawtobr3 = 1;
            b->pcl_step = 3;
            b->pos = b->digits = b->value = 0;
            return true;
        }
        return false;
    case 3: /* after \033&l4096a: <26|2>a6d1E */
        if (b->pos == 0) {
            if (c >= '0' && c <= '9') {
                if (++b->digits > 2) return false;
                b->value = b->value * 10 + (c - '0');
                return true;
            }
            if (c == 'a' && b->digits && (b->value == 26 || b->value == 2)) {
                b->pos = 1;
                return true;
            }
            return false;
        }
        if (c != (uint8_t)"6d1E"[b->pos - 1]) return false;
        if (++b->pos == 5) {
            b->pcl_step = 4;
            b->pos = b->digits = b->value = 0;
        }
        return true;
    case 4: /* \033&u<1..4 digits>D */
        if (!pcl_prefix_digits(b, c, "\033&u", 'D')) return false;
        if (!b->pos && !b->digits) b->pcl_step = 5;
        return true;
    case 5: /* \033*t<1..4 digits>R */
        if (!pcl_prefix_digits(b, c, "\033*t", 'R')) return false;
        if (!b->pos && !b->digits) b->pcl_step = b->rawtobr3 ? 7 : 6;
        return true;
    case 6: /* \033&l<1..4 digits>S */
        if (!pcl_prefix_digits(b, c, "\033&l", 'S')) return false;
        if (!b->pos && !b->digits) b->state = RASTER_START;
        return true;
    case 7: /* rawtobr3 post-resolution: optional \033&l<digits>S or directly \033*b1030m */
        if (b->pos == 0) { if (c != '\033') return false; b->pos = 1; return true; }
        if (c == '&') {
            b->pcl_step = 6;
            b->pos = 2; /* "\033&" already matched */
            b->digits = 0;
            return true;
        }
        if (c == '*') {
            b->state = RASTER_START;
            b->pos = 2; /* "\033*" of "\033*b1030m" already matched */
            b->digits = 0;
            return true;
        }
        return false;
    default:
        return false;
    }
}

static bool accept(mfc7360_boundary_t *b, uint8_t c)
{
    switch (b->state) {
    case WAKE:
        if (!c) return ++b->wake <= 128;
        b->state = UEL;
        /* fall through */
    case UEL:
    case FOOTER_UEL:
        if (c != (uint8_t)uel[b->pos]) return false;
        if (++b->pos == sizeof(uel) - 1) {
            b->state = b->state == UEL ? PJL : (b->rawtobr3 ? ENDED : FOOTER_LF);
            b->pos = 0;
        }
        return true;
    case FOOTER_LF:
        if (c != '\n') return false;
        b->state = ENDED;
        return true;
    case PJL:
        if (!b->line_len && c == '\033' && b->name[0]) {
            b->state = UEL;
            b->pos = 1;
        } else if (c == '\n') {
            b->line[b->line_len] = '\0';
            b->line_len = 0;
            return pjl_line(b);
        } else {
            if (c < 32 || c > 126 || b->line_len == sizeof(b->line) - 1) return false;
            b->line[b->line_len++] = (char)c;
        }
        return true;
    case PCL:
        return pcl_setup(b, c);
    case BETWEEN_PAGES:
        if (!b->pos && c == '\033') {
            /* ESC is common to UEL and the next local raster page. */
            b->pos = 1;
            return true;
        }
        if (b->pos == 1 && c == '%') {
            b->state = UEL;
            b->pos = 2;
            return true;
        }
        b->state = RASTER_START;
        /* fall through */
    case RASTER_START:
        if (c != (uint8_t)raster[b->pos]) return false;
        if (++b->pos == sizeof(raster) - 1) {
            b->state = BAND_HEADER;
            b->pos = b->digits = b->value = b->bands_seen = 0;
        }
        return true;
    case BAND_HEADER:
        if (c >= '0' && c <= '9') {
            if (++b->digits > 5) return false;
            b->value = b->value * 10 + (c - '0');
            return b->value <= 16352;
        }
        if (c == 'w' && b->digits && b->value >= 3) {
            b->band_left = b->value;
            b->row_count = 0;
            b->state = BAND_DATA;
            return true;
        }
        if (c != 'M' || b->digits != 4 || b->value != 1030 || !b->bands_seen) return false;
        b->state = FORM_FEED;
        return true;
    case BAND_DATA:
        if (b->band_left == b->value) b->row_count = (unsigned)c << 8;
        if (b->band_left == b->value - 1) {
            b->row_count |= c;
            if (!b->row_count || b->row_count > 128 || b->row_count > b->value - 2) return false;
        }
        if (--b->band_left == 0) {
            b->bands_seen = 1;
            b->digits = b->value = 0;
            b->state = BAND_HEADER;
        }
        return true;
    case FORM_FEED:
        if (c != '\f') return false;
        b->pages_seen = 1;
        b->state = BETWEEN_PAGES;
        return true;
    default:
        return false;
    }
}

mfc7360_boundary_result_t mfc7360_boundary_feed(mfc7360_boundary_t *b,
    const uint8_t *data, size_t size, size_t *used)
{
    *used = 0;
    while (b->state != ENDED && b->state != UNKNOWN && *used < size) {
        if (!accept(b, data[(*used)++])) b->state = UNKNOWN;
    }
    return b->state == ENDED ? MFC7360_END : b->state == UNKNOWN ? MFC7360_UNKNOWN : MFC7360_MORE;
}
