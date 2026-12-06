#include "mfc7360_share.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { ++checks; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#define UEL "\033%-12345X"
#define PJL UEL "@PJL\n"
#define JOB PJL "@PJL JOB NAME=\"sample\"\n"
#define SETUP PJL "@PJL SET RESOLUTION = 600\n@PJL ENTER LANGUAGE = PCL\n" \
    "\033E\033&l1X\033&u600D\033*t600R\033&l0S"
#define RASTER "\033*b1030m"
#define PAGE_END "1030M\f"
#define FOOTER PJL "@PJL EOJ NAME=\"sample\"\n" UEL "\n"
#define BAND "3w\0\1\xff"
/* Framing only: the opaque raster payload purposely contains a complete fake EOJ. */
#define FAKE_EOJ PJL "@PJL EOJ NAME=\"sample\"\n" UEL "\n"
#define WAKE "\0\0\0\0"
static const uint8_t one[] = WAKE JOB SETUP RASTER BAND PAGE_END FOOTER;
static const uint8_t two[] = WAKE JOB SETUP RASTER BAND PAGE_END SETUP RASTER BAND PAGE_END FOOTER;
static const uint8_t body[] = WAKE JOB SETUP RASTER BAND PAGE_END;
static const uint8_t footer[] = FOOTER;

static void fixture(const uint8_t *data, size_t size)
{
    const size_t chunks[] = {1, 3, 64, 253, 8192, size};
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
        mfc7360_boundary_t b = {0};
        size_t step = chunks[i];
        for (size_t off = 0; off < size;) {
            size_t n = size - off < step ? size - off : step, used = 0;
            CHECK(mfc7360_boundary_feed(&b, data + off, n, &used) ==
                  (off + n == size ? MFC7360_END : MFC7360_MORE));
            CHECK(used == n);
            off += n;
        }
    }
}

static void invalid(const uint8_t *data, size_t n)
{
    mfc7360_boundary_t b = {0};
    size_t used = 0;
    CHECK(mfc7360_boundary_feed(&b, data, n, &used) == MFC7360_UNKNOWN);
    CHECK(used && used <= n);
    CHECK(mfc7360_boundary_feed(&b, one, sizeof(one) - 1, &used) == MFC7360_UNKNOWN);
    CHECK(!used);
}

static void boundaries(void)
{
    fixture(one, sizeof(one) - 1);
    fixture(two, sizeof(two) - 1);
    for (size_t i = 0; i < sizeof(two) - 1; ++i) {
        mfc7360_boundary_t b = {0};
        size_t used;
        CHECK(mfc7360_boundary_feed(&b, two, i, &used) == MFC7360_MORE && used == i);
        CHECK(mfc7360_boundary_feed(&b, two + i, sizeof(two) - 1 - i, &used) == MFC7360_END &&
              used == sizeof(two) - 1 - i);
    }
    uint8_t joined[2 * (sizeof(one) - 1)];
    memcpy(joined, one, sizeof(one) - 1);
    memcpy(joined + sizeof(one) - 1, one, sizeof(one) - 1);
    mfc7360_boundary_t b = {0};
    size_t used;
    CHECK(mfc7360_boundary_feed(&b, joined, sizeof(joined), &used) == MFC7360_END);
    CHECK(used == sizeof(one) - 1);
    CHECK(mfc7360_boundary_feed(&b, joined + used, sizeof(one) - 1, &used) == MFC7360_END && used == 0);
    b = (mfc7360_boundary_t){0};
    CHECK(mfc7360_boundary_feed(&b, body, sizeof(body) - 1, &used) == MFC7360_MORE);
    CHECK(mfc7360_boundary_feed(&b, footer, sizeof(footer) - 2, &used) == MFC7360_MORE);
    CHECK(mfc7360_boundary_feed(&b, footer + sizeof(footer) - 2, 1, &used) == MFC7360_END);

    /* Split an entire fake EOJ across transfers while inside the declared band. */
    static const char start[] = WAKE JOB SETUP RASTER;
    static const uint8_t fake[] = "\0\1" FAKE_EOJ;
    static const uint8_t tail[] = PAGE_END FOOTER;
    char length[20];
    int count = snprintf(length, sizeof(length), "%zuw", sizeof(fake) - 1);
    CHECK(count > 0 && (size_t)count < sizeof(length));
    b = (mfc7360_boundary_t){0};
    CHECK(mfc7360_boundary_feed(&b, (const uint8_t *)start, sizeof(start) - 1, &used) == MFC7360_MORE);
    CHECK(mfc7360_boundary_feed(&b, (const uint8_t *)length, (size_t)count, &used) == MFC7360_MORE);
    for (size_t i = 0; i < sizeof(fake) - 1; ++i)
        CHECK(mfc7360_boundary_feed(&b, fake + i, 1, &used) == MFC7360_MORE && used == 1);
    CHECK(mfc7360_boundary_feed(&b, tail, sizeof(tail) - 1, &used) == MFC7360_END);

#define INVALID(s) invalid((const uint8_t *)(s), sizeof(s) - 1)
    INVALID(JOB SETUP RASTER "999999999999999999999w");
    INVALID(JOB SETUP RASTER "16353w");
    INVALID(JOB SETUP RASTER "2w\0\1");
    INVALID(JOB SETUP RASTER "3w\0\0\xff");
    INVALID(JOB SETUP RASTER "3w\0\2\xff");
    INVALID(JOB SETUP RASTER PAGE_END FOOTER);
    INVALID(JOB SETUP RASTER BAND PAGE_END PJL "@PJL EOJ NAME=\"other\"\n" UEL "\n");
    INVALID(JOB PJL "@PJL INFO STATUS\n");
    INVALID(JOB PJL "@PJL SET RESOLUTION = 600;RESET\n");
    INVALID(JOB SETUP "\033*b1031m");
    INVALID(JOB SETUP RASTER BAND PAGE_END SETUP FOOTER);
    INVALID(JOB SETUP RASTER BAND PAGE_END PJL "@PJL EOJ NAME=\"sample\"\n" UEL "X");
#undef INVALID
}

static void disk_fixture(const char *path)
{
    FILE *fp = fopen(path, "rb");
    CHECK(fp && fseek(fp, 0, SEEK_END) == 0);
    long length = ftell(fp);
    CHECK(length > 0 && length <= 1024 * 1024 && fseek(fp, 0, SEEK_SET) == 0);
    uint8_t *data = malloc((size_t)length);
    CHECK(data && fread(data, 1, (size_t)length, fp) == (size_t)length);
    CHECK(fclose(fp) == 0);
    fixture(data, (size_t)length);
    free(data);
}

/* Fake USB delivers only the admitted prefix and completes on a separate step.
 * In an actual adapter the buffer remains pinned until this completion. */
static mfc7360_ticket_t submitted(mfc7360_share_t *s, mfc7360_ticket_t job,
    mfc7360_io_t kind, const uint8_t *data, size_t offered, size_t expected)
{
    mfc7360_ticket_t ticket = {0};
    CHECK(mfc7360_share_submit(s, job, kind, data, offered, &ticket) == expected);
    CHECK((ticket.id != 0) == (expected != 0));
    return ticket;
}

static void schedule(void)
{
    mfc7360_share_t s = {0};
    CHECK(!mfc7360_share_attach(&s, 0x04f9, 0x0270));
    CHECK(!mfc7360_share_mount(&s, 0));
    CHECK(mfc7360_share_attach(&s, 0x04f9, 0x024d));
    uint64_t mount = mfc7360_share_mount(&s, 0);
    CHECK(mount && !mfc7360_share_mount(&s, 0));
    CHECK(!mfc7360_share_request(&s, MFC7360_REMOTE_PRINT, mount + 1, 0, 1).id);
    CHECK(!mfc7360_share_request(&s, MFC7360_MAINTENANCE, 0, 0, 0).id);
    mfc7360_ticket_t phone = mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 0, 40);
    mfc7360_ticket_t pc = mfc7360_share_request(&s, MFC7360_REMOTE_PRINT, mount, 0, 40);
    mfc7360_ticket_t next = mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 0, 40);
    CHECK(phone.id && pc.id && next.id);
    CHECK(!mfc7360_share_request(&s, MFC7360_LOCAL_SCAN, 0, 0, 40).id);
    CHECK(!mfc7360_share_grant(&s, pc, 1) && mfc7360_share_grant(&s, phone, 1));
    CHECK(!mfc7360_share_cancel(&s, phone, mount));
    CHECK(!mfc7360_share_cancel(&s, pc, 0));
    submitted(&s, pc, MFC7360_PRINT_IN, NULL, 16, 0);
    submitted(&s, pc, MFC7360_MAINT_OUT, one, 1, 0);
    mfc7360_ticket_t t = submitted(&s, phone, MFC7360_PRINT_OUT, one, sizeof(one) - 1, sizeof(one) - 1);
    CHECK(!mfc7360_share_finish(&s, phone, true));
    CHECK(!mfc7360_share_grant(&s, pc, 1));
    CHECK(mfc7360_share_complete(&s, t, true, sizeof(one) - 1));
    mfc7360_ticket_t local_in = submitted(&s, phone, MFC7360_PRINT_IN, NULL, 16, 16);
    CHECK(!mfc7360_share_complete(&s, t, true, sizeof(one) - 1));
    CHECK(mfc7360_share_complete(&s, local_in, true, 5));
    CHECK(mfc7360_share_finish(&s, phone, true));
    CHECK(s.session == mount && !mfc7360_share_grant(&s, next, 2) && mfc7360_share_grant(&s, pc, 2));
    submitted(&s, pc, MFC7360_PRINT_IN, NULL, 32, 0);  /* no background pre-read */
    CHECK(!mfc7360_share_finish(&s, pc, true));
    t = submitted(&s, pc, MFC7360_PRINT_OUT, body, sizeof(body) - 1, sizeof(body) - 1);
    CHECK(!mfc7360_share_complete(&s, local_in, true, 5));
    CHECK(mfc7360_share_complete(&s, t, true, sizeof(body) - 1));
    CHECK(!mfc7360_share_finish(&s, pc, true));  /* an arbitrarily long gap is not an end */
    CHECK(!mfc7360_share_grant(&s, next, 3));
    uint8_t combined[sizeof(footer) - 1 + sizeof(one) - 1];
    memcpy(combined, footer, sizeof(footer) - 1);
    memcpy(combined + sizeof(footer) - 1, one, sizeof(one) - 1);
    t = submitted(&s, pc, MFC7360_PRINT_OUT, combined, sizeof(combined), sizeof(footer) - 1);
    CHECK(!mfc7360_share_finish(&s, pc, true));
    CHECK(mfc7360_share_complete(&s, t, true, sizeof(footer) - 1));
    submitted(&s, pc, MFC7360_PRINT_OUT, one, sizeof(one) - 1, 0);
    t = submitted(&s, pc, MFC7360_PRINT_IN, NULL, 32, 32);
    CHECK(mfc7360_share_complete(&s, t, true, 7));
    CHECK(mfc7360_share_finish(&s, pc, true));
    CHECK(s.session == mount && mfc7360_share_grant(&s, next, 5));
    CHECK(mfc7360_share_cancel(&s, next, 0));  /* clean: not submitted */
    CHECK(!mfc7360_share_grant(&s, pc, 6));

    mfc7360_ticket_t stale = mfc7360_share_request(&s, MFC7360_LOCAL_SCAN, 0, 7, 1);
    CHECK(stale.id && !mfc7360_share_grant(&s, stale, 8));
    mfc7360_ticket_t scan = mfc7360_share_request(&s, MFC7360_REMOTE_SCAN, mount, 8, 20);
    CHECK(mfc7360_share_grant(&s, scan, 9));
    submitted(&s, scan, MFC7360_PRINT_OUT, one, 1, 0);
    t = submitted(&s, scan, MFC7360_SCAN_IN, NULL, 32, 32);
    CHECK(mfc7360_share_complete(&s, t, true, 32));
    CHECK(mfc7360_share_finish(&s, scan, true));
    CHECK(mfc7360_share_unmount(&s, mount));
    mfc7360_ticket_t maintenance = mfc7360_share_request(&s, MFC7360_MAINTENANCE, 0, 11, 0);
    CHECK(maintenance.id && !mfc7360_share_mount(&s, 11));
    CHECK(mfc7360_share_grant(&s, maintenance, 11));
    CHECK(!mfc7360_share_mount(&s, 11));
    CHECK(mfc7360_share_finish(&s, maintenance, true));
    uint64_t remount = mfc7360_share_mount(&s, 12);
    CHECK(remount && remount != mount);
}

static void faults(void)
{
    for (unsigned scenario = 0; scenario < 6; ++scenario) {
        mfc7360_share_t s = {0};
        CHECK(mfc7360_share_attach(&s, 0x04f9, 0x024d));
        uint64_t mount = mfc7360_share_mount(&s, 0);
        mfc7360_ticket_t pc = mfc7360_share_request(&s, MFC7360_REMOTE_PRINT, mount, 0, 20);
        mfc7360_ticket_t phone = mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 0, 20);
        CHECK(mfc7360_share_grant(&s, pc, 1));
        mfc7360_ticket_t delayed = {0};
        if (scenario == 0) {
            submitted(&s, pc, MFC7360_PRINT_OUT, (const uint8_t *)"unknown", 7, 0);
        } else {
            delayed = submitted(&s, pc, MFC7360_PRINT_OUT, one, sizeof(one) - 1, sizeof(one) - 1);
            if (scenario == 1) {
                CHECK(mfc7360_share_cancel(&s, pc, mount));
                CHECK(!mfc7360_share_grant(&s, phone, 2));
                CHECK(!mfc7360_share_complete(&s, delayed, true, sizeof(one) - 1));
            } else if (scenario == 2) {
                CHECK(!mfc7360_share_complete(&s, delayed, true, sizeof(one) - 2));
            } else if (scenario == 3) {
                CHECK(mfc7360_share_complete(&s, delayed, true, sizeof(one) - 1));
                CHECK(!mfc7360_share_finish(&s, pc, false));
            } else if (scenario == 4) {
                mfc7360_share_detach(&s);
                CHECK(!mfc7360_share_attach(&s, 0x04f9, 0x024d));
                CHECK(!mfc7360_share_complete(&s, delayed, true, sizeof(one) - 1));
            } else {
                CHECK(mfc7360_share_unmount(&s, mount));
                CHECK(!mfc7360_share_grant(&s, phone, 2));
                CHECK(!mfc7360_share_complete(&s, delayed, true, sizeof(one) - 1));
            }
        }
        CHECK(!mfc7360_share_grant(&s, phone, 3));
        CHECK(!mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 3, 0).id);
        if (scenario < 4) CHECK(s.session == mount && s.quarantined);
        mfc7360_share_detach(&s);
        CHECK(mfc7360_share_attach(&s, 0x04f9, 0x024d));
        CHECK(!mfc7360_share_grant(&s, phone, 4) && !mfc7360_share_finish(&s, pc, true));
        phone = mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 4, 0);
        CHECK(mfc7360_share_grant(&s, phone, 4));
        mfc7360_ticket_t fresh = submitted(&s, phone, MFC7360_PRINT_OUT, one, 1, 1);
        CHECK(!mfc7360_share_complete(&s, delayed, true, sizeof(one) - 1));
        CHECK(mfc7360_share_complete(&s, fresh, true, 1));
        CHECK(mfc7360_share_finish(&s, phone, true));
    }
}

static void expire_and_bounds(void)
{
    mfc7360_share_t s = {0};
    CHECK(mfc7360_share_attach(&s, 0x04f9, 0x024d));
    mfc7360_ticket_t maintenance = mfc7360_share_request(&s, MFC7360_MAINTENANCE, 0, 2, 2);
    CHECK(maintenance.id && !mfc7360_share_mount(&s, 3));
    /* No grant poll is required to reclaim the expired maintenance waiter. */
    uint64_t mount = mfc7360_share_mount(&s, 4);
    CHECK(mount && !mfc7360_share_grant(&s, maintenance, 4));
    mfc7360_ticket_t pc = mfc7360_share_request(&s, MFC7360_REMOTE_PRINT, mount, 4, 0);
    CHECK(pc.id && mfc7360_share_grant(&s, pc, 4));
    mfc7360_ticket_t phone = mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 4, UINT64_MAX);
    CHECK(phone.id);
    submitted(&s, pc, MFC7360_PRINT_OUT, NULL, 1, 0);
    submitted(&s, pc, MFC7360_PRINT_OUT, one, MFC7360_SHARE_MAX_IO + 1u, 0);
    submitted(&s, pc, MFC7360_PRINT_OUT, one, 0, 0);
    mfc7360_ticket_t t = submitted(&s, pc, MFC7360_PRINT_OUT, body, sizeof(body) - 1, sizeof(body) - 1);
    CHECK(mfc7360_share_complete(&s, t, true, sizeof(body) - 1));
    CHECK(!mfc7360_share_grant(&s, phone, 90004));
    CHECK(!mfc7360_share_finish(&s, pc, true));
    t = submitted(&s, pc, MFC7360_PRINT_OUT, footer, sizeof(footer) - 1, sizeof(footer) - 1);
    CHECK(mfc7360_share_complete(&s, t, true, sizeof(footer) - 1));
    CHECK(mfc7360_share_finish(&s, pc, true));
    CHECK(!mfc7360_share_grant(&s, phone, 90004));
    CHECK(s.session == mount);
}

/* Model a device whose bulk IN would expose the last job's reply to whoever
 * reads it first. Keep one DMA request pinned between enqueue and callback. */
typedef struct {
    mfc7360_ticket_t pending;
    const uint8_t *out;
    size_t length, count;
    uint8_t wire[3 * sizeof(one)];
    uint8_t reply;
} fake_t;

static void fake_out(fake_t *usb, mfc7360_share_t *s, mfc7360_ticket_t job,
    const uint8_t *data, size_t size)
{
    CHECK(!usb->pending.id);
    usb->pending = submitted(s, job, MFC7360_PRINT_OUT, data, size, size);
    usb->out = data;
    usb->length = size;
}

static void fake_pump(fake_t *usb, mfc7360_share_t *s, uint8_t reply)
{
    CHECK(usb->pending.id && usb->length <= sizeof(usb->wire) - usb->count);
    memcpy(usb->wire + usb->count, usb->out, usb->length);
    usb->count += usb->length;
    usb->reply = reply;
    CHECK(mfc7360_share_complete(s, usb->pending, true, usb->length));
    usb->pending = (mfc7360_ticket_t){0};
}

static int fake_read(fake_t *usb, mfc7360_share_t *s, mfc7360_ticket_t job)
{
    mfc7360_ticket_t t;
    if (!mfc7360_share_submit(s, job, MFC7360_PRINT_IN, NULL, 1, &t)) return -1;
    int value = usb->reply;
    usb->reply = 0;
    CHECK(mfc7360_share_complete(s, t, true, 1));
    return value;
}

static void same_mount_wire_order(void)
{
    mfc7360_share_t s = {0};
    fake_t usb = {0};
    uint8_t local[sizeof(one) - 1];
    memset(local, 'L', sizeof(local));  /* opaque local encoder output in this test */
    CHECK(mfc7360_share_attach(&s, 0x04f9, 0x024d));
    uint64_t mount = mfc7360_share_mount(&s, 0);
    CHECK(mount);
    mfc7360_ticket_t pc = mfc7360_share_request(&s, MFC7360_REMOTE_PRINT, mount, 0, 0);
    CHECK(pc.id);
    fake_out(&usb, &s, pc, one, sizeof(one) - 1);
    mfc7360_ticket_t phone = mfc7360_share_request(&s, MFC7360_LOCAL_PRINT, 0, 1, 40);
    CHECK(phone.id && !mfc7360_share_grant(&s, phone, 1));
    fake_pump(&usb, &s, 'P');
    CHECK(fake_read(&usb, &s, phone) == -1);
    CHECK(fake_read(&usb, &s, pc) == 'P');
    CHECK(mfc7360_share_finish(&s, pc, !usb.reply));
    CHECK(mfc7360_share_grant(&s, phone, 2));
    fake_out(&usb, &s, phone, local, sizeof(local));
    mfc7360_ticket_t pc2 = mfc7360_share_request(&s, MFC7360_REMOTE_PRINT, mount, 2, 40);
    CHECK(pc2.id && !mfc7360_share_grant(&s, pc2, 2));
    fake_pump(&usb, &s, 'L');
    CHECK(fake_read(&usb, &s, pc2) == -1);
    CHECK(fake_read(&usb, &s, phone) == 'L');
    CHECK(mfc7360_share_finish(&s, phone, !usb.reply));
    CHECK(mfc7360_share_grant(&s, pc2, 3));
    fake_out(&usb, &s, pc2, one, sizeof(one) - 1);
    fake_pump(&usb, &s, 'Q');
    CHECK(fake_read(&usb, &s, pc2) == 'Q');
    CHECK(mfc7360_share_finish(&s, pc2, !usb.reply));
    CHECK(s.session == mount && usb.count == 3 * sizeof(local));
    CHECK(!memcmp(usb.wire, one, sizeof(local)));
    CHECK(!memcmp(usb.wire + sizeof(local), local, sizeof(local)));
    CHECK(!memcmp(usb.wire + 2 * sizeof(local), one, sizeof(local)));
}

int main(int argc, char **argv)
{
    boundaries();
    schedule();
    faults();
    expire_and_bounds();
    same_mount_wire_order();
    for (int i = 1; i < argc; ++i) disk_fixture(argv[i]);
    printf("MFC-7360 sharing foundation: %u checks, 0 failures (%d encoder fixtures)\n", checks, argc - 1);
    return 0;
}
