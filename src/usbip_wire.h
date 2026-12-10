#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USBIP_PORT 3240
#define USBIP_VERSION 0x0111
#define USBIP_REQ_LIST 0x8005
#define USBIP_REQ_IMPORT 0x8003
#define USBIP_CMD_SUBMIT 1
#define USBIP_CMD_UNLINK 2
#define USBIP_RET_SUBMIT 3
#define USBIP_RET_UNLINK 4
#define USBIP_HEADER 48
#define USBIP_BUSID_SIZE 32
#define USBIP_DEVICE_SIZE 312
#define USBIP_MAX_INTERFACES 8
#define USBIP_BUSID "1-1"
#define USBIP_MAX_PAYLOAD (64u * 1024u)
// Bulk transfers are streamed, so a single OUT URB may be much larger than the
// control buffer; usbprint submits the whole Windows test page in one URB.
#define USBIP_MAX_BULK (16u * 1024u * 1024u)
#define USBIP_MAX_CONTROL 4096u
#define USBIP_SHORT_NOT_OK 1u
#define USBIP_ZERO_PACKET 0x40u

// Linux errno values on the wire, not the local libc errno namespace.
enum {
    UIP_EIO = 5, UIP_ENOMEM = 12, UIP_EBUSY = 16, UIP_ENODEV = 19, UIP_EINVAL = 22,
    UIP_EPIPE = 32, UIP_EOVERFLOW = 75, UIP_EOPNOTSUPP = 95, UIP_ECONNRESET = 104,
    UIP_ETIMEDOUT = 110, UIP_EREMOTEIO = 121,
};

typedef struct {
    uint32_t command, seq, flags, length, unlink_seq;
    uint8_t ep, setup[8];
    bool in;
    int rejection; // Non-fatal errors, if the following frame is well-bounded.
} usbip_request_t;

typedef struct {
    uint32_t speed;
    uint16_t devnum, vid, pid, release;
    uint8_t cls, subclass, protocol, config, configs, interfaces;
} usbip_device_t;

void usbip_put32(uint8_t *out, uint32_t value);
uint16_t usbip_operation(const uint8_t in[8]);
void usbip_operation_reply(uint8_t out[8], uint16_t op, uint32_t status);
bool usbip_busid_matches(const uint8_t in[USBIP_BUSID_SIZE]);
void usbip_device_encode(uint8_t out[USBIP_DEVICE_SIZE], const usbip_device_t *dev);
// False means the stream cannot safely be continued. On success an OUT
// SUBMIT has length bytes of payload even if the request must be rejected.
bool usbip_request_decode(const uint8_t in[USBIP_HEADER], uint32_t devid, usbip_request_t *out);
void usbip_transfer_reply(uint8_t out[USBIP_HEADER], uint32_t cmd, uint32_t seq, int status, uint32_t actual);

// Build the USB Printer Class 1.1 GET_DEVICE_ID reply: a two-byte big-endian
// IEEE 1284 string length followed by the string itself. USBPRINT reads that
// prefix to derive its hardware ID, then appends a NUL; a bare string makes the
// port USBPRINT\UnknownPrinter. Returns the number of bytes to transfer, never
// more than max_length or capacity.
unsigned usbip_printer_id_encode(uint8_t *out, unsigned capacity, const char *id, unsigned max_length);

// Streaming detector for the PJL end-of-job marker "@PJL EOJ" (case
// insensitive) and the PostScript end marker "%%EOF" (case sensitive). The
// proxy uses it to close the local 9100 job at the real end of a Windows job
// instead of guessing from an idle timeout.
typedef struct {
    uint8_t match;    // prefix of "@PJL EOJ" matched so far
    uint8_t ps_match; // prefix of "%%EOF" matched so far
    uint8_t ps_state; // 0 = stream head, 1 = %!PS seen, 2 = not PostScript
    uint8_t ps_head;  // bytes of "%!PS" matched so far
    bool seen;        // a complete marker was seen in this stream
    bool ps;          // the marker was PostScript %%EOF, not PJL
} usbip_eoj_t;

void usbip_eoj_reset(usbip_eoj_t *e);
// True once a marker has been seen (including a marker ending in this chunk).
bool usbip_eoj_feed(usbip_eoj_t *e, const uint8_t *data, size_t len);

// Build the configuration descriptor Windows should see for the virtual
// printer: the original header, the selected printer-class interface and its
// endpoints, renumbered to interface 0, with bNumInterfaces=1. Returns the
// descriptor length, or 0 if cfg is malformed or printer_if is absent. This
// keeps devices whose printer is not interface 0 (e.g. Canon interface 1)
// bindable by usbprint.sys.
unsigned usbip_config_printer_only(uint8_t *out, unsigned cap, const uint8_t *cfg,
                                   unsigned cfg_len, unsigned printer_if);

// Same, but keeps one scanner interface as interface 1 (printer stays 0) and
// sets bNumInterfaces=2. Returns the descriptor length or 0.
unsigned usbip_config_printer_scanner(uint8_t *out, unsigned cap, const uint8_t *cfg,
                                      unsigned cfg_len, unsigned printer_if, unsigned scanner_if);
