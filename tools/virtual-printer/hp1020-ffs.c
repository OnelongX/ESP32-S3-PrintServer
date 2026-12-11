// Virtual HP LaserJet 1020 over FunctionFS (gadget side).
//
// The ESP32-S3 is the USB host; this daemon runs on a gadget-capable Linux
// board (Raspberry Pi Zero / any OTG board) and presents a LaserJet 1020:
//
//   cold  : IEEE-1284 id WITHOUT "FWVER:" -> the device must upload sihp1020.dl
//   loaded: after the 126151-byte payload arrives, run.sh rebinds the gadget;
//           the post-load id has "FWVER:" -> the device may start print jobs
//
// Bulk OUT is captured to a file for tools/bjl_decode.py.
//
// Build: cc -O2 -Wall -o hp1020-ffs hp1020-ffs.c
// Usage: hp1020-ffs <ffs-dir> <cold|loaded> <capture-file>
//   e.g. hp1020-ffs /dev/ffs-hp1020 cold /tmp/hp1020-cold.bin
//
// Exit 10 = the sihp payload arrived; run.sh must rebind the gadget.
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

#define VID 0x03f0
#define PID 0x2b17
#define EP_OUT 0x01
#define EP_IN 0x82
#define PKT 64
#define SIHP_LEN 126151u

static const char cold_id[] =
    "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ZJS,ACL;DES:HP LaserJet 1020;"
    "CLS:PRINTER;";
static const char loaded_id[] =
    "MFG:Hewlett-Packard;MDL:HP LaserJet 1020;CMD:ZJS,ACL;DES:HP LaserJet 1020;"
    "CLS:PRINTER;FWVER:20051014;";

struct __attribute__((packed)) ffs_descs {
    struct usb_functionfs_descs_head_v2 head;
    uint32_t fs_count;
    struct usb_config_descriptor fs_config;
    struct usb_interface_descriptor fs_if;
    struct usb_endpoint_descriptor_no_audio fs_out;
    struct usb_endpoint_descriptor_no_audio fs_in;
};

static struct ffs_descs descs = {
    .head = {
        .magic = cpu_to_le32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2),
        .length = cpu_to_le32(sizeof descs),
        .flags = cpu_to_le32(FUNCTIONFS_HAS_FS_DESC),
    },
    .fs_count = cpu_to_le32(4),
    .fs_config = {
        .bLength = USB_DT_CONFIG_SIZE,
        .bDescriptorType = USB_DT_CONFIG,
        .wTotalLength = cpu_to_le16(USB_DT_CONFIG_SIZE + USB_DT_INTERFACE_SIZE +
                                    2 * USB_DT_ENDPOINT_SIZE),
        .bNumInterfaces = 1,
        .bConfigurationValue = 1,
        .iConfiguration = 0,
        .bmAttributes = USB_CONFIG_ATT_ONE,
        .bMaxPower = 50,
    },
    .fs_if = {
        .bLength = USB_DT_INTERFACE_SIZE,
        .bDescriptorType = USB_DT_INTERFACE,
        .bInterfaceNumber = 0,
        .bAlternateSetting = 0,
        .bNumEndpoints = 2,
        .bInterfaceClass = USB_CLASS_PRINTER,
        .bInterfaceSubClass = 1,
        .bInterfaceProtocol = 2,
        .iInterface = 0,
    },
    .fs_out = {
        .bLength = USB_DT_ENDPOINT_SIZE,
        .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = EP_OUT,
        .bmAttributes = USB_ENDPOINT_XFER_BULK,
        .wMaxPacketSize = cpu_to_le16(PKT),
    },
    .fs_in = {
        .bLength = USB_DT_ENDPOINT_SIZE,
        .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = EP_IN,
        .bmAttributes = USB_ENDPOINT_XFER_BULK,
        .wMaxPacketSize = cpu_to_le16(PKT),
    },
};

struct __attribute__((packed)) ffs_strings {
    struct usb_functionfs_strings_head head;
    uint16_t lang[1];
};

static void handle_setup(int ep0, const char *id)
{
    struct usb_ctrlrequest req;
    if (read(ep0, &req, sizeof req) != (ssize_t)sizeof req) {
        perror("read setup");
        return;
    }
    // Printer class GET_DEVICE_ID: bRequestType 0xA1, bRequest 0.
    if ((req.bRequestType & USB_TYPE_MASK) == USB_TYPE_CLASS &&
        (req.bRequestType & USB_DIR_IN) && req.bRequest == 0) {
        size_t len = strlen(id);
        size_t want = le16toh(req.wLength);
        if (len > want) len = want;
        if (write(ep0, id, len) != (ssize_t)len) perror("write 1284 id");
    } else {
        (void)write(ep0, "", 0);
    }
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s <ffs-dir> <cold|loaded> <capture-file>\n", argv[0]);
        return 2;
    }
    const char *ffs = argv[1];
    const int loaded = !strcmp(argv[2], "loaded");
    const char *capture = argv[3];
    const char *id = loaded ? loaded_id : cold_id;

    char path[256];
    snprintf(path, sizeof path, "%s/ep0", ffs);
    int ep0 = open(path, O_RDWR | O_NONBLOCK);
    if (ep0 < 0) { perror(path); return 1; }
    if (ioctl(ep0, FUNCTIONFS_ENABLE, 0) != 0) { perror("FUNCTIONFS_ENABLE"); return 1; }
    if (write(ep0, &descs, sizeof descs) != (ssize_t)sizeof descs) { perror("descriptors"); return 1; }
    struct ffs_strings strs = {
        .head = {
            .magic = cpu_to_le32(FUNCTIONFS_STRINGS_MAGIC),
            .length = cpu_to_le32(sizeof strs),
            .str_count = cpu_to_le32(0),
            .lang_count = cpu_to_le32(1),
        },
        .lang = {cpu_to_le16(0x0409)},
    };
    if (write(ep0, &strs, sizeof strs) != (ssize_t)sizeof strs) { perror("strings"); return 1; }

    snprintf(path, sizeof path, "%s/ep1", ffs);
    int out = open(path, O_RDWR | O_NONBLOCK);
    if (out < 0) { perror(path); return 1; }

    FILE *cap = fopen(capture, "wb");
    size_t total = 0;
    uint8_t buf[PKT];
    int uploaded = 0;
    for (;;) {
        struct pollfd fds[2] = {{ep0, POLLIN, 0}, {out, POLLIN, 0}};
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }
        if (fds[0].revents & POLLIN) {
            struct usb_functionfs_event ev;
            ssize_t n = read(ep0, &ev, sizeof ev);
            if (n == (ssize_t)sizeof ev && ev.type == FUNCTIONFS_EVENT_SETUP) handle_setup(ep0, id);
            else if (n == (ssize_t)sizeof ev && (ev.type == FUNCTIONFS_EVENT_DISABLE ||
                                                 ev.type == FUNCTIONFS_EVENT_UNBIND))
                break;
        }
        if (fds[1].revents & POLLIN) {
            ssize_t got = read(out, buf, sizeof buf);
            if (got <= 0) {
                if (got < 0 && errno == EAGAIN) continue;
                if (got == 0) continue;
                perror("ep1 read");
                break;
            }
            if (cap) { fwrite(buf, 1, (size_t)got, cap); fflush(cap); }
            total += (size_t)got;
            if (!loaded && total >= SIHP_LEN) {
                fprintf(stderr, "sihp payload received (%zu bytes)\n", total);
                uploaded = 1;
                break;
            }
        }
    }
    if (cap) fclose(cap);
    close(out);
    close(ep0);
    if (uploaded) {
        FILE *f = fopen("/tmp/hp1020-uploaded", "w");
        if (f) { fputs("sihp\n", f); fclose(f); }
        return 10;
    }
    return 0;
}
