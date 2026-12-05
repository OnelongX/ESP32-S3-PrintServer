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
