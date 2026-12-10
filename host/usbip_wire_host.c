#include "usbip_wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

static uint32_t field(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int main(void)
{
    uint8_t op[8] = {1, 0x11, 0x80, 5};
    CHECK(usbip_operation(op) == USBIP_REQ_LIST);
    op[3] = 3;
    CHECK(usbip_operation(op) == USBIP_REQ_IMPORT);
    op[7] = 1;
    CHECK(!usbip_operation(op));
    usbip_operation_reply(op, USBIP_REQ_IMPORT, 1);
    CHECK(!memcmp(op, "\x01\x11\x00\x03\x00\x00\x00\x01", 8));
    op[3] = 5;
    op[2] = 0x80;
    op[7] = 0;
    op[1] = 0x10;
    CHECK(!usbip_operation(op));

    const usbip_device_t dev = {.speed = 2, .devnum = 27,
        .vid = 0x04a9, .pid = 0x176d, .release = 0x0102, .config = 1, .configs = 1, .interfaces = 3};
    uint8_t d[USBIP_DEVICE_SIZE];
    usbip_device_encode(d, &dev);
    CHECK(!strcmp((char *)d, "/sys/devices/platform/oneprint/usb1/1-1"));
    CHECK(usbip_busid_matches(d + 256));
    CHECK(field(d + 288) == 1 && field(d + 292) == 27 && field(d + 296) == 2);
    CHECK(!memcmp(d + 300, "\x04\xa9\x17\x6d\x01\x02\x00\x00\x00\x01\x01\x03", 12));
    ++d[287];
    CHECK(!usbip_busid_matches(d + 256));

    const uint32_t devid = 0x0001001b;
    uint8_t h[USBIP_HEADER] = {
        0,0,0,1, 0,0,0,7, 0,1,0,27, 0,0,0,1, 0,0,0,0,
        0,0,0,1, 0,0,0,18, 0,0,0,0, 255,255,255,255, 0,0,0,0,
        0x80,6,0,1,0,0,18,0,
    };
    usbip_request_t r;
    CHECK(usbip_request_decode(h, devid, &r) && !r.rejection);
    CHECK(r.in && r.length == 18 && r.seq == 7 && r.flags == USBIP_SHORT_NOT_OK && !r.ep);
    CHECK(!memcmp(r.setup, "\x80\x06\x00\x01\x00\x00\x12\x00", 8));
    h[46] = 17;
    // A transfer buffer larger than wLength is legal (usbprint submits 1024
    // bytes for a 4-byte GET_DEVICE_ID probe); a smaller one is not.
    CHECK(usbip_request_decode(h, devid, &r) && !r.rejection);
    h[46] = 19;
    CHECK(usbip_request_decode(h, devid, &r) && r.rejection == -UIP_EINVAL);
    h[46] = 18;
    h[15] = 0;
    CHECK(usbip_request_decode(h, devid, &r) && r.rejection == -UIP_EINVAL && !r.in);
    h[15] = 1;
    usbip_put32(h + 24, 4097);
    h[46] = 1;
    h[47] = 16;
    CHECK(usbip_request_decode(h, devid, &r) && r.rejection == -UIP_EOPNOTSUPP);
    usbip_put32(h + 16, 5);
    usbip_put32(h + 24, USBIP_MAX_PAYLOAD);
    CHECK(usbip_request_decode(h, devid, &r) && !r.rejection && r.in && r.ep == 5);
    usbip_put32(h + 24, 261187);           // one usbprint test-page URB
    CHECK(usbip_request_decode(h, devid, &r) && r.length == 261187);
    usbip_put32(h + 24, USBIP_MAX_BULK);
    CHECK(usbip_request_decode(h, devid, &r) && !r.rejection && r.length == USBIP_MAX_BULK);
    usbip_put32(h + 24, USBIP_MAX_BULK + 1);
    CHECK(!usbip_request_decode(h, devid, &r));
    usbip_put32(h + 24, UINT32_MAX);
    CHECK(!usbip_request_decode(h, devid, &r));
    // Control transfers keep the smaller 64 KiB bound.
    usbip_put32(h + 16, 0);
    h[46] = 0;
    h[47] = 0;
    usbip_put32(h + 24, USBIP_MAX_PAYLOAD + 1);
    CHECK(!usbip_request_decode(h, devid, &r));
    usbip_put32(h + 16, 5);
    usbip_put32(h + 24, 8);
    usbip_put32(h + 32, 1);
    CHECK(!usbip_request_decode(h, devid, &r));
    usbip_put32(h + 32, 0);
    CHECK(!usbip_request_decode(h, devid + 1, &r));
    h[15] = 2;
    CHECK(!usbip_request_decode(h, devid, &r));
    h[15] = 0;
    h[19] = 16;
    CHECK(!usbip_request_decode(h, devid, &r));
    h[19] = 0;
    h[3] = 2;
    h[7] = 8;
    h[23] = 7;
    CHECK(usbip_request_decode(h, devid, &r) && r.command == USBIP_CMD_UNLINK && r.seq == 8 && r.unlink_seq == 7);
    // A cancelled bulk URB is still a valid UNLINK.
    h[19] = 1;
    CHECK(usbip_request_decode(h, devid, &r) && r.command == USBIP_CMD_UNLINK && r.ep == 1);
    h[19] = 0;
    h[3] = 0xff;
    CHECK(!usbip_request_decode(h, devid, &r));

    usbip_transfer_reply(h, USBIP_RET_SUBMIT, 7, -UIP_EREMOTEIO, 47);
    CHECK(field(h) == 3 && field(h + 4) == 7 && field(h + 20) == 0xffffff87);
    CHECK(field(h + 24) == 47 && field(h + 32) == UINT32_MAX);
    for (int i = 0; i < 3; i++) CHECK(!field(h + 8 + 4 * i));
    usbip_transfer_reply(h, USBIP_RET_UNLINK, 8, -UIP_ECONNRESET, 0);
    CHECK(field(h) == 4 && field(h + 4) == 8 && field(h + 20) == 0xffffff98);
    for (int i = 24; i < USBIP_HEADER; ++i) CHECK(!h[i]);

    // USB Printer Class 1.1 GET_DEVICE_ID: two-byte total length first.
    static const char id[] =
        "MFG:Brother;CMD:PJL,PCL,PCLXL;MDL:MFC-7470D;CLS:PRINTER;CID:Brother Laser Type1;";
    uint8_t e[128];
    CHECK(strlen(id) == 80);
    CHECK(usbip_printer_id_encode(e, sizeof(e), id, 4) == 4);
    CHECK(!memcmp(e, "\x00\x50MF", 4));
    CHECK(usbip_printer_id_encode(e, sizeof(e), id, 1009) == 82);
    CHECK(e[0] == 0 && e[1] == 80 && !memcmp(e + 2, id, 80));
    CHECK(usbip_printer_id_encode(e, sizeof(e), id, 0) == 0);
    CHECK(usbip_printer_id_encode(e, sizeof(e), id, 1) == 1 && e[0] == 0);
    CHECK(usbip_printer_id_encode(e, sizeof(e), "", 100) == 0);
    CHECK(usbip_printer_id_encode(e, 8, "ABCDEFGHIJ", 100) == 8);
    CHECK(e[0] == 0 && e[1] == 6 && !memcmp(e + 2, "ABCDEF", 6));

    // PJL end-of-job detector: chunk boundaries, case, and a false JOB match.
    usbip_eoj_t eoj;
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"@PJL JOB\n", 9) && !eoj.seen);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"@PJL EO", 7) && !eoj.seen);
    CHECK(usbip_eoj_feed(&eoj, (const uint8_t *)"J\r\n", 3) && eoj.seen);
    usbip_eoj_reset(&eoj);
    static const char lower_eoj[] = "xx@pjL eOjyy";
    CHECK(usbip_eoj_feed(&eoj, (const uint8_t *)lower_eoj, strlen(lower_eoj)) && eoj.seen);
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"@PJL EO", 7));
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"X", 1) && !eoj.seen);

    // Multi-page PJL stream: page form feeds are not end-of-job; only the one
    // @PJL EOJ at the end closes it. Feed in odd-sized chunks.
    static const char pages[] =
        "@PJL JOB NAME=\"multi\"\r\n"
        "page one\r\n\x0c"
        "page two\r\n\x0c"
        "page three\r\n\x0c"
        "@PJL EOJ\r\n";
    usbip_eoj_reset(&eoj);
    size_t total = sizeof(pages) - 1, off = 0, step = 1;
    while (off < total) {
        size_t take = step < total - off ? step : total - off;
        (void)usbip_eoj_feed(&eoj, (const uint8_t *)pages + off, take);
        // The final "@PJL EOJ\r\n" is the last 10 bytes; before it no
        // end-of-job may be reported.
        if (off + take < total - 10) CHECK(!eoj.seen);
        off += take;
        step = step % 17 + 1;
    }
    CHECK(eoj.seen);
    CHECK(!eoj.ps); // the multi-page stream ended with PJL, not PostScript
    // Pages without EOJ must stay open for the 5 s idle fallback.
    static const char no_eoj[] = "@PJL JOB NAME=\"x\"\r\npage\r\n\x0c";
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)no_eoj, sizeof(no_eoj) - 1) && !eoj.seen);
    // PostScript DSC trailer "%%EOF" is only honored after a %!PS magic; a
    // binary/PCL stream that happens to contain it must stay open.
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"%%EOF", 5) && !eoj.seen);
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"\x1b@%%EOF", 7) && !eoj.seen);
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"%!PS\n%%EO", 9) && !eoj.seen);
    CHECK(usbip_eoj_feed(&eoj, (const uint8_t *)"F\n", 2) && eoj.seen && eoj.ps);
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"%!PS\n%%eof", 9) && !eoj.seen);
    usbip_eoj_reset(&eoj);
    CHECK(!usbip_eoj_feed(&eoj, (const uint8_t *)"\r\n%!PS\n%%EO", 11) && !eoj.seen);
    CHECK(usbip_eoj_feed(&eoj, (const uint8_t *)"F", 1) && eoj.seen && eoj.ps);
    usbip_eoj_reset(&eoj);
    CHECK(usbip_eoj_feed(&eoj, (const uint8_t *)"@PJL EOJ", 9) && eoj.seen && !eoj.ps);

    // Printer-only config: the printer may be interface 1 (Canon) or 0
    // (Brother); both must be exposed as interface 0 with two endpoints.
    static const uint8_t canon_like[] = {
        9, 2, 62, 0, 2, 1, 0, 0x80, 50,
        9, 4, 0, 0, 3, 0xff, 0, 0, 0,
        7, 5, 0x07, 2, 64, 0, 0,
        7, 5, 0x88, 2, 64, 0, 0,
        7, 5, 0x89, 3, 8, 0, 10,
        9, 4, 1, 0, 2, 7, 1, 2, 0,
        7, 5, 0x01, 2, 64, 0, 0,
        7, 5, 0x82, 2, 64, 0, 0,
    };
    static const uint8_t brother_like[] = {
        9, 2, 48, 0, 2, 1, 0, 0x80, 50,
        9, 4, 0, 0, 2, 7, 1, 2, 0,
        7, 5, 0x01, 2, 64, 0, 0,
        7, 5, 0x82, 2, 64, 0, 0,
        9, 4, 1, 0, 1, 0xff, 0, 0, 0,
        7, 5, 0x07, 2, 64, 0, 0,
    };
    uint8_t c[128];
    unsigned cn = usbip_config_printer_only(c, sizeof(c), canon_like, sizeof(canon_like), 1);
    CHECK(cn == 32);
    CHECK(c[2] == 32 && c[3] == 0 && c[4] == 1);
    CHECK(c[10] == 4 && c[11] == 0 && c[13] == 2 && c[14] == 7 && c[15] == 1 && c[16] == 2);
    CHECK(c[18 + 1] == 5 && c[18 + 2] == 0x01);
    CHECK(c[25 + 1] == 5 && c[25 + 2] == 0x82);
    unsigned bn = usbip_config_printer_only(c, sizeof(c), brother_like, sizeof(brother_like), 0);
    CHECK(bn == 32 && c[11] == 0 && c[13] == 2 && c[14] == 7);
    CHECK(usbip_config_printer_only(c, sizeof(c), canon_like, sizeof(canon_like), 9) == 0);
    CHECK(usbip_config_printer_only(c, 16, canon_like, sizeof(canon_like), 1) == 0);

    // Scanner export: printer becomes interface 0, scanner interface 1.
    unsigned cs = usbip_config_printer_scanner(c, sizeof(c), canon_like, sizeof(canon_like), 1, 0);
    CHECK(cs == 62);
    CHECK(c[2] == 62 && c[3] == 0 && c[4] == 2);
    CHECK(c[9 + 2] == 0 && c[9 + 4] == 2 && c[9 + 5] == 7);   // printer
    CHECK(c[18 + 2] == 0x01 && c[25 + 2] == 0x82);
    CHECK(c[32 + 2] == 1 && c[32 + 4] == 3 && c[32 + 5] == 0xff); // scanner
    CHECK(c[41 + 2] == 0x07 && c[48 + 2] == 0x88 && c[55 + 2] == 0x89);
    unsigned bs = usbip_config_printer_scanner(c, sizeof(c), brother_like, sizeof(brother_like), 0, 1);
    CHECK(bs == 48);
    CHECK(c[4] == 2 && c[9 + 2] == 0 && c[9 + 5] == 7);
    CHECK(c[32 + 2] == 1 && c[32 + 4] == 1 && c[32 + 5] == 0xff);
    CHECK(c[41 + 2] == 0x07);
    CHECK(usbip_config_printer_scanner(c, sizeof(c), canon_like, sizeof(canon_like), 1, 1) == 0);
    puts("USB/IP wire: discovery, descriptors, control, bounds, malformed frames, 1284 ID, multi-page PJL EOJ/PS EOF, printer-only/scanner config and replies passed");
    return 0;
}
