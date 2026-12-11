// Virtual Canon LBP3000 (CAPT) over FunctionFS — skeleton.
//
// The CAPT protocol is modelled from the QEMU fixture (src/qemu_capt_peer.h):
// commands are [cmd u16 LE][total u16 LE][payload]; replies are n bytes whose
// length is echoed in reply[2..3]. The real ASIC semantics are unknown, so this
// gadget validates the USB/command/reply flow and captures raster blocks for
// tools/lbp3000_raster_verify.py — not timing, paper or print quality.
//
// Build: cc -O2 -Wall -o capt-ffs capt-ffs.c
// Usage: capt-ffs <ffs-dir> <raster-out>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/usb/ch9.h>
#include <linux/usb/functionfs.h>

#define VID 0x04a9
#define PID 0x266a
#define EP_OUT 0x01
#define EP_IN 0x82
#define PKT 64
#define MAX_PKT 16384

static struct __attribute__((packed)) {
    struct usb_functionfs_descs_head_v2 head;
    uint32_t fs_count;
    struct usb_config_descriptor fs_config;
    struct usb_interface_descriptor fs_if;
    struct usb_endpoint_descriptor_no_audio fs_out;
    struct usb_endpoint_descriptor_no_audio fs_in;
} descs = {
    .head = {
        .magic = cpu_to_le32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2),
        .length = cpu_to_le32(sizeof descs),
        .flags = cpu_to_le32(FUNCTIONFS_HAS_FS_DESC),
    },
    .fs_count = cpu_to_le32(4),
    .fs_config = {
        .bLength = USB_DT_CONFIG_SIZE, .bDescriptorType = USB_DT_CONFIG,
        .wTotalLength = cpu_to_le16(USB_DT_CONFIG_SIZE + USB_DT_INTERFACE_SIZE + 2 * USB_DT_ENDPOINT_SIZE),
        .bNumInterfaces = 1, .bConfigurationValue = 1, .bmAttributes = USB_CONFIG_ATT_ONE, .bMaxPower = 50,
    },
    .fs_if = {
        .bLength = USB_DT_INTERFACE_SIZE, .bDescriptorType = USB_DT_INTERFACE,
        .bNumEndpoints = 2, .bInterfaceClass = 0xff, // CAPT printers are vendor-specific
    },
    .fs_out = {
        .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = EP_OUT, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = cpu_to_le16(PKT),
    },
    .fs_in = {
        .bLength = USB_DT_ENDPOINT_SIZE, .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = EP_IN, .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = cpu_to_le16(PKT),
    },
};

typedef struct {
    uint8_t prefix[8];
    uint8_t reply[42];
    size_t seen, total, reply_len, reply_pos;
    uint16_t cmd, decoded, printed;
    unsigned setups, fired, ended, errors;
    bool uninit, page_open, raster_seen;
} peer_t;

static void put16(uint8_t *d, uint16_t v) { d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); }

// Returns the reply length (0 = no reply, -1 = protocol violation).
static int packet(peer_t *p)
{
    size_t n = 6;
    if (p->reply_pos != p->reply_len || p->ended) return -1;
    switch (p->cmd) {
    case 0xa1a1: n = 14; break;
    case 0xa2a0: n = 8; break;
    case 0xe0a0: break;
    case 0xa0a8: n = sizeof p->reply; break;
    case 0xa3a2: case 0xe0a3: case 0xe0a2: case 0xe0a4: case 0xe1a1: break;
    case 0xe0a5: p->uninit = false; break;
    case 0xe0a6: if (p->total != 6 || p->setups) return -1; ++p->setups; break;
    case 0xd0a9:
        if (p->setups != 1 || p->uninit || p->page_open || p->decoded != p->printed) return -1;
        p->page_open = true; p->raster_seen = false; return 0;
    case 0xc0a0:
        if (!p->page_open || p->total <= 4) return -1;
        p->raster_seen = true; return 0;
    case 0xc0a4:
        if (!p->page_open || !p->raster_seen || p->total != 4) return -1;
        p->page_open = false; ++p->decoded; return 0;
    case 0xe0a7:
        if (p->total != 6 || p->decoded == p->printed ||
            (p->prefix[4] | (p->prefix[5] << 8)) != p->decoded) return -1;
        p->printed = p->decoded; ++p->fired; break;
    case 0xe0a9:
        if (!p->fired || p->printed != p->decoded || p->total != 6 ||
            p->prefix[4] != 0x34 || p->prefix[5] != 0x12) return -1;
        ++p->ended; break;
    default: return -1;
    }
    memset(p->reply, 0, sizeof p->reply);
    put16(p->reply, p->cmd);
    put16(p->reply + 2, (uint16_t)n);
    if (p->cmd == 0xa2a0 && n >= 8) put16(p->reply + 6, 0x1234);
    if (p->cmd == 0xe0a0 || p->cmd == 0xa0a8) put16(p->reply + 4, p->uninit ? 0x30 : 0);
    if (p->cmd == 0xa0a8) {
        put16(p->reply + 18, p->decoded); put16(p->reply + 22, p->printed);
        put16(p->reply + 24, p->printed); put16(p->reply + 38, p->decoded);
    }
    p->reply_pos = 0;
    p->reply_len = n;
    return (int)n;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <ffs-dir> <raster-out>\n", argv[0]); return 2; }
    const char *ffs = argv[1], *raster_out = argv[2];
    char path[256];
    snprintf(path, sizeof path, "%s/ep0", ffs);
    int ep0 = open(path, O_RDWR | O_NONBLOCK);
    if (ep0 < 0) { perror(path); return 1; }
    if (ioctl(ep0, FUNCTIONFS_ENABLE, 0) != 0) { perror("FUNCTIONFS_ENABLE"); return 1; }
    if (write(ep0, &descs, sizeof descs) != (ssize_t)sizeof descs) { perror("descs"); return 1; }
    static struct __attribute__((packed)) {
        struct usb_functionfs_strings_head head;
        uint16_t lang[1];
    } strs = {
        .head = {.magic = cpu_to_le32(FUNCTIONFS_STRINGS_MAGIC), .length = cpu_to_le32(sizeof strs),
                 .str_count = cpu_to_le32(0), .lang_count = cpu_to_le32(1)},
        .lang = {cpu_to_le16(0x0409)},
    };
    if (write(ep0, &strs, sizeof strs) != (ssize_t)sizeof strs) { perror("strings"); return 1; }

    snprintf(path, sizeof path, "%s/ep1", ffs); // EP 0x01 OUT
    int out = open(path, O_RDWR | O_NONBLOCK);
    snprintf(path, sizeof path, "%s/ep2", ffs); // EP 0x82 IN
    int in = open(path, O_RDWR | O_NONBLOCK);
    if (out < 0 || in < 0) { perror("endpoints"); return 1; }

    FILE *raster = fopen(raster_out, "wb");
    peer_t p = {.uninit = true, .decoded = 7, .printed = 7};
    uint8_t buf[PKT], pkt[MAX_PKT];
    for (;;) {
        struct pollfd fds[3] = {{ep0, POLLIN, 0}, {out, POLLIN, 0}, {in, POLLOUT, 0}};
        if (poll(fds, 3, -1) < 0) { if (errno == EINTR) continue; break; }
        if (fds[0].revents & POLLIN) {
            struct usb_functionfs_event ev;
            if (read(ep0, &ev, sizeof ev) == (ssize_t)sizeof ev &&
                (ev.type == FUNCTIONFS_EVENT_DISABLE || ev.type == FUNCTIONFS_EVENT_UNBIND)) break;
        }
        if (fds[1].revents & POLLIN) {
            ssize_t got = read(out, buf, sizeof buf);
            if (got <= 0) { if (got == 0) continue; if (errno == EAGAIN) continue; break; }
            for (ssize_t i = 0; i < got; ++i) {
                if (p.seen < MAX_PKT) pkt[p.seen] = buf[i];
                if (++p.seen == 4) {
                    p.cmd = (uint16_t)(pkt[0] | (pkt[1] << 8));
                    p.total = (size_t)(pkt[2] | (pkt[3] << 8));
                    if (p.total < 4 || p.total > MAX_PKT) { ++p.errors; p.seen = p.total = 0; }
                }
                if (p.total && p.seen == p.total) {
                    memcpy(p.prefix, pkt, 8);
                    if (raster && p.cmd == 0xc0a0 && p.total > 4)
                        fwrite(pkt + 4, 1, p.total - 4, raster);
                    if (packet(&p) < 0) ++p.errors;
                    fflush(raster);
                    p.seen = p.total = 0;
                }
            }
        }
        if (fds[2].revents & POLLOUT && p.reply_pos < p.reply_len) {
            size_t n = p.reply_len - p.reply_pos;
            if (n > 6) n = 6; // the fixture's replies are consumed six bytes at a time
            ssize_t w = write(in, p.reply + p.reply_pos, n);
            if (w > 0) p.reply_pos += (size_t)w;
            else if (w < 0 && errno != EAGAIN) break;
        }
    }
    if (raster) fclose(raster);
    close(in); close(out); close(ep0);
    fprintf(stderr, "capt peer: decoded=%u printed=%u fired=%u ended=%u errors=%u\n",
            p.decoded, p.printed, p.fired, p.ended, p.errors);
    return p.errors ? 1 : 0;
}
