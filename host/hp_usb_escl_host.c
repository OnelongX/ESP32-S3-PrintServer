// Replay HP's separate vendor eSCL function. No real USB or HP configuration changes.
#include "hp_usb_escl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OK "HTTP/1.1 200 OK\r\n"
#define BUSY "HTTP/1.1 503 Busy\r\nContent-Length: 0\r\n\r\n"
#define JPEG "\xff\xd8" "data" "\xff\xd9"
enum mode { FIXED, CHUNKS, CANCEL, BLOCKED, OTHER_JOB, WRONG_PATH, BAD_LENGTH, SHORT_JPEG, SILENT, WAKE_503 };
typedef struct {
    enum mode mode;
    int writes, docs, deletes, sleeps;
    size_t n, step;
    uint64_t ms;
    bool gray, stopped, stuck, warning;
    const char *reply;
    char image[16];
} mock_t;

static int send_req(void *u, const uint8_t *p, size_t len, int timeout)
{
    mock_t *m = u;
    const char *req = (const char *)p;
    assert(timeout > 0 && strlen(req) == len && (!m->reply || !*m->reply));
    ++m->writes;
    if (!strncmp(req, "GET /eSCL/ScannerStatus ", 24)) {
        assert(m->writes == 1 || m->mode == OTHER_JOB || m->mode == WAKE_503);
        m->reply = m->mode == OTHER_JOB ? OK "Content-Length: 21\r\n\r\n<s>Processing</s>    " :
                   m->mode == WAKE_503 ? (m->writes <= 2 ? BUSY : OK "Content-Length: 11\r\n\r\n<s>Idle</s>") :
                   m->mode == SILENT ? "" : OK "Content-Length: 11\r\n\r\n<s>Idle</s>";
    } else if (!strncmp(req, "POST /eSCL/ScanJobs ", 20)) {
        assert(m->writes == 2 || (m->mode == WAKE_503 && m->writes == 4));
        assert(strstr(req, m->gray ? ">Grayscale8<" : ">RGB24<"));
        assert(strstr(req, ">Platen<") && strstr(req, "<scan:DocumentFormatExt>image/jpeg"));
        assert(strstr(req, "<pwg:Width>2480<") && strstr(req, "<pwg:Height>3508<"));
        assert(atoi(strstr(req, "Content-Length: ") + 16) == (int)strlen(strstr(req, "\r\n\r\n") + 4));
        m->reply = m->mode == BLOCKED ? BUSY : m->mode == WRONG_PATH ?
            "HTTP/1.1 201 Created\r\nLocation: /eSCL/ScanJobs/../wrong\r\n\r\n" :
            "HTTP/1.1 201 Created\r\nLocation: http://HPLIP:0/eSCL/ScanJobs/sku-42\r\nContent-Length: 0\r\n\r\n";
    } else if (strstr(req, "GET /eSCL/ScanJobs/sku-42/NextDocument HTTP/1.1")) {
        assert(m->writes >= 3);
        ++m->docs;
        m->reply = m->mode == BAD_LENGTH ? OK "Content-Length: 8000000000\r\n\r\n" :
                   m->mode == SHORT_JPEG ? OK "Content-Length: 6\r\n\r\n\xff\xd8" "data" :
                   m->mode == CHUNKS ? (m->docs == 1 ? BUSY :
                       OK "Transfer-Encoding: chunked\r\n\r\n1;foo=1\r\n\xff\r\n7\r\n\xd8" "data\xff\xd9\r\n0\r\nEnd: ok\r\n\r\n") :
                   OK "Content-Length: 8\r\n\r\n" JPEG;
    } else {
        assert(strstr(req, "DELETE /eSCL/ScanJobs/sku-42 HTTP/1.1"));
        ++m->deletes;
        m->reply = "HTTP/1.1 204 No Content\r\n\r\n";
    }
    return (int)len;
}

static int recv_bytes(void *u, uint8_t *p, size_t cap, int timeout)
{
    mock_t *m = u;
    assert(m->reply && cap == 4096);
    if (!*m->reply) { m->ms += timeout; return PIXMA_ETIMEDOUT; }
    size_t n = strlen(m->reply);
    if (n > m->step) n = m->step;
    memcpy(p, m->reply, n);
    m->reply += n;
    return (int)n;
}

static int emit(void *u, const uint8_t *p, size_t n)
{
    mock_t *m = u;
    assert(m->n + n <= sizeof m->image);
    memcpy(m->image + m->n, p, n);
    m->n += n;
    if (m->mode == CANCEL) m->stopped = true;
    return m->stopped;
}

static void pause_ms(void *u, int ms) { mock_t *m = u; m->ms += ms; ++m->sleeps; }
static uint64_t clock_ms(void *u) { return ((mock_t *)u)->ms; }
static void mark(void *u) { ((mock_t *)u)->stuck = true; }
static void phase(void *u, const char *name) { if (!strcmp(name, "hp_webscan")) ((mock_t *)u)->warning = true; }

static int run(mock_t *m, int dpi, bool adf)
{
    pixma_io_t io = {.ctx=m, .write=send_req, .read=recv_bytes, .now_ms=clock_ms,
                     .sleep_ms=pause_ms, .unsynced=mark, .phase=phase};
    pixma_params_t p = {.dpi=dpi, .w=2480*dpi/300, .h=3508*dpi/300, .adf=adf};
    return hp_usb_escl_scan(&io, &p, m->gray, emit, m, &m->stopped);
}

int main(void)
{
    for (int i = 0; i <= SILENT; ++i) {
        static const int expected[] = {0,0,PIXMA_ECANCELED,PIXMA_EBUSY,PIXMA_EBUSY,
                                       PIXMA_EPROTO,PIXMA_EPROTO,PIXMA_EPROTO,PIXMA_ETIMEDOUT};
        mock_t m = {.mode=i, .step=i == FIXED ? 4096 : 1, .gray=i == CHUNKS};
        assert(run(&m, i == FIXED ? 600 : i == CHUNKS ? 75 : 300, false) == expected[i]);
        assert(m.deletes == (i <= CANCEL || i == SHORT_JPEG));
        assert(m.stuck == (i == BAD_LENGTH || i == WRONG_PATH || i == SILENT));
        assert(m.warning == (i == BLOCKED));
        if (i == OTHER_JOB) assert(m.writes == 9 && m.sleeps == 8);
        if (i == CHUNKS) assert(m.docs == 2 && m.sleeps == 1);
        if (i < CANCEL) assert(m.n == 8 && !memcmp(m.image, JPEG, 8));
    }
    mock_t wake = {.mode = WAKE_503, .step = 4096};
    assert(run(&wake, 300, false) == PIXMA_OK);
    assert(wake.sleeps == 2 && wake.deletes == 1 && wake.n == 8 && !memcmp(wake.image, JPEG, 8));
    mock_t m = {0};
    assert(run(&m, 150, false) == PIXMA_EINVAL && run(&m, 300, true) == PIXMA_EINVAL && !m.writes);
    puts("HP DeskJet 2700/2722 USB eSCL replay OK");
}
