// Invariants every registered printer driver must satisfy, plus the guarantee
// that the bench-reference encoders (*-ref / *-jbig1) are never auto-selected.
// Run after any change to printers.c or to a driver struct.
#include "printer_driver.h"

#include <stdio.h>
#include <string.h>

// oki_hiperc.c pins the PSRAM figures its colour check sees (host tests only).
void oki_hiperc_test_psram(size_t free_bytes, size_t largest_block);

static int failures;

static void fail(const printer_driver_t *d, const char *what)
{
    printf("FAIL %s: %s\n", d && d->id ? d->id : "(null driver)", what);
    failures++;
}

static bool is_reference_encoder(const printer_driver_t *d)
{
    // HP Laser 107 / MFP 136 now have an exact, protocol-gated production
    // match. Other bench-only JBIG1 profiles remain excluded from automatic
    // selection through the -jbig1 suffix.
    return d->id && (strstr(d->id, "-ref") ||
                     (strstr(d->id, "-jbig1") && strcmp(d->id, "hp-qpdl3-jbig1")));
}

static void device_id_of(const printer_driver_t *d, char *out, size_t n)
{
    snprintf(out, n, "MFG:%s;MDL:%s;CMD:;", d->usb_mfg ? d->usb_mfg : "", d->usb_mdl ? d->usb_mdl : "");
}

typedef struct {
    uint8_t buf[8192];
    size_t len;
    char note[64];
} sink_t;

static int sink_write(void *ctx, const uint8_t *data, size_t n)
{
    sink_t *s = ctx;
    if (s->len + n <= sizeof(s->buf)) {
        memcpy(s->buf + s->len, data, n);
        s->len += n;
    }
    return (int)n;
}

static void sink_note(void *ctx, const char *what, int cmd, int status)
{
    sink_t *s = ctx;
    (void)cmd;
    (void)status;
    snprintf(s->note, sizeof(s->note), "%s", what ? what : "");
}

// oki-hiperc keeps advertising colour at 300 and 600 dpi. A colour page that
// does not fit in the PSRAM the board can still hand out is refused before any
// page data is produced, monochrome is unaffected, and the refusal is not
// reported as a printer link failure.
static void check_oki_hiperc(void)
{
    const printer_driver_t *d = printer_driver_find("oki-hiperc");
    if (!d) {
        printf("FAIL oki-hiperc: not registered\n");
        failures++;
        return;
    }
    if (!d->color || !printer_driver_has_dpi(d, 300) || !printer_driver_has_dpi(d, 600))
        fail(d, "advertisement changed: colour at 300 and 600 dpi stays advertised");

    sink_t s;
    printer_io_t io = {.write = sink_write, .note = sink_note, .ctx = &s};

    oki_hiperc_test_psram(0, 0);     // native default: no limit
    memset(&s, 0, sizeof(s));
    void *job = d->job_begin(d, &io, 600, 0);
    if (!job) {
        fail(d, "600 dpi job_begin failed");
        return;
    }
    if (d->page_begin(job, 4960, 7016, 3))
        fail(d, "colour 600 dpi refused without a memory limit");
    if (d->job_end(job))
        fail(d, "job_end after an accepted colour page");

    oki_hiperc_test_psram(1u << 20, 1u << 20);     // 1 MiB of PSRAM left
    memset(&s, 0, sizeof(s));
    job = d->job_begin(d, &io, 600, 0);
    if (!job) {
        fail(d, "600 dpi job_begin failed");
        return;
    }
    const size_t header = s.len;
    if (!d->page_begin(job, 4960, 7016, 3))
        fail(d, "colour 600 dpi accepted with 1 MiB of PSRAM");
    else if (strcmp(s.note, "color-out-of-memory"))
        fail(d, "a refused colour page did not report color-out-of-memory");
    else if (s.len != header)
        fail(d, "a refused colour page still wrote page data");
    if (d->job_end(job))
        fail(d, "a refused job looked like a printer link failure");

    memset(&s, 0, sizeof(s));
    job = d->job_begin(d, &io, 600, 0);
    if (!job) {
        fail(d, "600 dpi job_begin failed");
        return;
    }
    if (d->page_begin(job, 4960, 7016, 1))
        fail(d, "monochrome 600 dpi refused by the colour memory gate");
    if (d->job_end(job))
        fail(d, "job_end after a monochrome page");

    oki_hiperc_test_psram(0, 0);
}

// PCL-XL page attributes: a one-sided page carries SimplexPageMode (0x34) and
// no duplex attribute, a two-sided page carries DuplexPageMode (0x35, 1 = long
// edge, 0 = short edge) plus the side it lands on (0x36: front, then back).
// The driver buffers a whole page before it flushes, so the stream is checked
// after the job has ended.
typedef struct {
    uint8_t *buf;
    size_t len, cap;
} big_sink_t;

static uint8_t pclxl_stream[1 << 20];

static int big_write(void *ctx, const uint8_t *data, size_t n)
{
    big_sink_t *s = ctx;
    if (s->len + n <= s->cap) {
        memcpy(s->buf + s->len, data, n);
        s->len += n;
    }
    return (int)n;
}

static int find_seq(const uint8_t *buf, size_t len, const uint8_t *seq, size_t n)
{
    for (size_t i = 0; i + n <= len; i++)
        if (!memcmp(buf + i, seq, n))
            return (int)i;
    return -1;
}

static void check_pclxl_duplex(void)
{
    const printer_driver_t *d = printer_driver_find("generic-pclxl");
    if (!d) {
        printf("FAIL generic-pclxl: not registered\n");
        failures++;
        return;
    }
    const uint8_t simplex[4] = {0xc0, 0x00, 0xf8, 0x34};
    const uint8_t duplex_long[4] = {0xc0, 0x01, 0xf8, 0x35};
    const uint8_t duplex_short[4] = {0xc0, 0x00, 0xf8, 0x35};
    const uint8_t front[4] = {0xc0, 0x00, 0xf8, 0x36};
    const uint8_t back[4] = {0xc0, 0x01, 0xf8, 0x36};
    const uint8_t row_tag[2] = {0xf8, 0x6d}; // ATTR_START_LINE: the first raster row
    big_sink_t s = {.buf = pclxl_stream, .cap = sizeof(pclxl_stream)};
    printer_io_t io = {.write = big_write, .ctx = &s};

    // One page, one side: SimplexPageMode and no duplex attribute at all.
    s.len = 0;
    io.sides = 0;
    void *job = d->job_begin(d, &io, 150, 0);
    if (!job) {
        fail(d, "one-sided job_begin failed");
        return;
    }
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job) || d->job_end(job))
        fail(d, "one-sided page failed");
    int row = find_seq(s.buf, s.len, row_tag, sizeof(row_tag));
    size_t hdr = row < 0 ? s.len : (size_t)row;
    if (find_seq(s.buf, hdr, simplex, sizeof(simplex)) < 0)
        fail(d, "a one-sided page carries no SimplexPageMode (0x34)");
    if (find_seq(s.buf, hdr, duplex_long, sizeof(duplex_long)) >= 0 ||
        find_seq(s.buf, hdr, duplex_short, sizeof(duplex_short)) >= 0 ||
        find_seq(s.buf, hdr, front, sizeof(front)) >= 0 ||
        find_seq(s.buf, hdr, back, sizeof(back)) >= 0)
        fail(d, "a one-sided page header carried a duplex page attribute");

    // Two pages, long edge: DuplexPageMode 1, front side first, back side after.
    s.len = 0;
    io.sides = 1;
    job = d->job_begin(d, &io, 150, 0);
    if (!job) {
        fail(d, "two-sided job_begin failed");
        return;
    }
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job))
        fail(d, "first two-sided page failed");
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job) || d->job_end(job))
        fail(d, "second two-sided page failed");
    row = find_seq(s.buf, s.len, row_tag, sizeof(row_tag));
    hdr = row < 0 ? s.len : (size_t)row;
    if (find_seq(s.buf, hdr, duplex_long, sizeof(duplex_long)) < 0)
        fail(d, "a two-sided page carries no DuplexPageMode (0x35 = long edge)");
    if (find_seq(s.buf, hdr, simplex, sizeof(simplex)) >= 0)
        fail(d, "a two-sided page also carried SimplexPageMode");
    int front_at = find_seq(s.buf, s.len, front, sizeof(front));
    int back_at = find_seq(s.buf, s.len, back, sizeof(back));
    if (front_at < 0 || (size_t)front_at >= hdr)
        fail(d, "the first page of a two-sided job is not the front side");
    if (back_at < 0)
        fail(d, "the second page of a two-sided job is not the back side");
    else if (front_at >= 0 && back_at < front_at)
        fail(d, "the back side was sent before the front side");

    // Short edge binding: DuplexPageMode 0.
    s.len = 0;
    io.sides = 2;
    job = d->job_begin(d, &io, 150, 0);
    if (!job) {
        fail(d, "short-edge job_begin failed");
        return;
    }
    if (d->page_begin(job, 1240, 1754, 1) || d->page_end(job) || d->job_end(job))
        fail(d, "short-edge page failed");
    row = find_seq(s.buf, s.len, row_tag, sizeof(row_tag));
    hdr = row < 0 ? s.len : (size_t)row;
    if (find_seq(s.buf, hdr, duplex_short, sizeof(duplex_short)) < 0)
        fail(d, "a short-edge job did not send DuplexPageMode 0");
    if (find_seq(s.buf, hdr, duplex_long, sizeof(duplex_long)) >= 0)
        fail(d, "a short-edge job sent the long-edge binding");
}

static void check_field_matches(void)
{
    static const struct {
        uint16_t vid, pid;
        const char *id, *product, *driver;
    } cases[] = {
        {0x04f9, 0x02fc, "MFG:Brother;MDL:DCP-J100;CMD:HBP,BRPJL;", NULL, NULL},
        {0x04f9, 0x02fc, "CMD:HBP,BRPJL;", NULL, NULL},
        {0x04f9, 0, "CMD:HBP;", "Brother MFC-J200", NULL},
        {0, 0, "MFG:Brother;MDL:DCP-J100;CMD:HBP;", NULL, NULL},
        {0x04f9, 0x006d, "MFG:Brother;MDL:HL-2260D;CMD:PJL,HBP;", NULL, "brother-hbp2260"},
        {0x04f9, 0x0368, "MFG:Brother;MDL:DCP-7080;CMD:PJL,HBP;", NULL, "brother-hbp2260"},
        {0x04f9, 0x0271, "MFG:Brother;MDL:MFC-7470D;CMD:PJL,PCL,PCLXL;", NULL, "brother-mfc7470d"},
        {0x04f9, 0x024d, "MFG:Brother;MDL:MFC-7360;CMD:PJL,HBP;", NULL, "brother-mfc7360"},
        {0x04b8, 0x0038, "MFG:EPSON;MDL:L300 Series;CMD:ESCPL2,BDC,D4,D4PX;", NULL, "epson-escp2"},
        {0x04b8, 0x007b, "MFG:EPSON;MDL:L310 Series;CMD:ESCPL2,BDC,D4,D4PX,END4;", NULL, "epson-escp2"},
        {0x17ef, 0x561c, "MFG:Lenovo;MDL:M7605D;CMD:PJL,HBP;", NULL, NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const printer_driver_t *d = printer_driver_match_usb(cases[i].vid, cases[i].pid, cases[i].id, cases[i].product);
        if (cases[i].driver ? (!d || strcmp(d->id, cases[i].driver)) : d != NULL)
            fail(d, cases[i].id);
    }
}

static void check_reference_matches(void)
{
    const printer_driver_t *pcl5 = printer_driver_find("generic-pcl5e");
    const printer_driver_t *pclxl = printer_driver_find("generic-pclxl");
    const printer_driver_t *ps = printer_driver_find("generic-ps");
    if (!pcl5 || pcl5->npapers < 3 || strcmp(pcl5->papers[2].pwg, "iso_a3_297x420mm"))
        fail(pcl5, "PCL5e A3 paper is not advertised");
    if (!pclxl || pclxl->npapers < 3 || strcmp(pclxl->papers[2].pwg, "iso_a3_297x420mm"))
        fail(pclxl, "PCL-XL A3 paper is not advertised");
    if (!ps || ps->npapers < 3 || strcmp(ps->papers[2].pwg, "iso_a3_297x420mm"))
        fail(ps, "PostScript A3 paper is not advertised");

    const printer_driver_t *d = printer_driver_match_usb(0x03f0, 0x6417, "", "HP LaserJet 5200");
    if (d != pclxl)
        fail(pclxl, "HP LaserJet 5200 did not select PCL-XL");
    d = printer_driver_match_usb(0x04b8, 0x0081, "", "EPSON L805 Series");
    if (!d || strcmp(d->id, "epson-escpr"))
        fail(d, "Epson L805 did not select ESC/P-R");
    d = printer_driver_match_usb(0x04e8, 0x9991,
        "MFG:Samsung;CMD:SPLC,FWV;MDL:CLP-310;", "CLP-310");
    if (d)
        fail(d, "SPLC/SPL-C must not select the legacy color QPDL encoder without IPP capabilities");
}


int main(void)
{
    int n = 0;
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        n++;
        if (!d->id || !*d->id)
            fail(d, "no id");
        if (!d->make_model || !*d->make_model)
            fail(d, "no make_model");
        if (d->nresolutions < 1 || d->nresolutions > PRINTER_MAX_RESOLUTIONS)
            fail(d, "nresolutions out of range");
        for (int k = 1; k < d->nresolutions && k < PRINTER_MAX_RESOLUTIONS; k++)
            if (d->resolutions[k] <= d->resolutions[k - 1])
                fail(d, "resolutions not strictly ascending");
        if (d->npapers < 1 || !d->papers)
            fail(d, "no papers");
        else if (!d->papers[0].name || !d->papers[0].pwg)
            fail(d, "default paper has no name/pwg");
        if (!d->job_begin || !d->page_begin || !d->page_line || !d->page_end || !d->job_end)
            fail(d, "missing job callback");
        if (d->duplex != DUPLEX_NONE && d->duplex != DUPLEX_NORMAL && d->duplex != DUPLEX_ROTATED)
            fail(d, "duplex out of range");
        if (d->margin_left < 0 || d->margin_right < 0 || d->margin_top < 0 || d->margin_bottom < 0)
            fail(d, "negative margin");
        if (d->id && printer_driver_find(d->id) != d)
            fail(d, "printer_driver_find does not return this driver");
        for (int j = 0; j < i; j++)
            if (printer_drivers[j]->id && d->id && !strcmp(printer_drivers[j]->id, d->id))
                fail(d, "duplicate id");
        if (d->nresolutions > 0 && d->npapers > 0 && !printer_driver_has_dpi(d, d->resolutions[d->nresolutions - 1]))
            fail(d, "default dpi not in resolutions");

        char device_id[256], urf[160];
        device_id_of(d, device_id, sizeof(device_id));
        printer_driver_urf(d, printer_driver_duplex(d, device_id), urf, sizeof(urf));
        if (!strstr(urf, "V1.4") || !strstr(urf, "RS"))
            fail(d, "URF string");
    }

    // A bench-reference encoder reproduces a bench emulator, not the vendor
    // format: no automatic path may return one, not even for its own VID:PID
    // or its own IEEE-1284 identity.
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        if (!is_reference_encoder(d))
            continue;
        char device_id[256];
        device_id_of(d, device_id, sizeof(device_id));
        if (printer_driver_match_usb(d->usb_vid, d->usb_pid, device_id, d->usb_mdl) == d)
            fail(d, "auto-selected by VID:PID + device-id");
        if (printer_driver_match_usb(0, 0, device_id, NULL) == d)
            fail(d, "auto-selected by device-id alone");
        if (printer_driver_match_usb(d->usb_vid, d->usb_pid, NULL, d->usb_mdl) == d)
            fail(d, "auto-selected by VID:PID + product string");
    }

    // The match kind of an exact VID:PID hit is reported as such.
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        if (!d->usb_vid || !d->usb_pid || is_reference_encoder(d))
            continue;
        if (strcmp(printer_driver_match_kind(d, d->usb_vid, d->usb_pid, NULL, NULL), "usb-id"))
            fail(d, "match_kind is not usb-id for its own VID:PID");
        break;
    }

    check_oki_hiperc();
    check_pclxl_duplex();
    check_field_matches();
    check_reference_matches();

    printf("%d drivers, %d failures\n", n, failures);
    return failures ? 1 : 0;
}
