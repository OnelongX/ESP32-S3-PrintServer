#pragma once

// Only the boundary needed to run the production session loop with a
// deterministic fake clock, byte stream and USB completions. Not an IDF ABI.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AF_INET 2
#define MSG_DONTWAIT 1
#define MSG_PEEK 4
static void usb_printer_share_end(void);
static bool usb_printer_share_active(void);
static bool usb_printer_local_waiting(void);
#define SHUT_RDWR 2
struct sockaddr_storage { uint16_t ss_family; uint16_t port; uint32_t addr; };
struct sockaddr_in { uint16_t sin_family; uint16_t sin_port; struct { uint32_t s_addr; } sin_addr; };
#define send fake_send
#define recv fake_recv
#define shutdown fake_shutdown
static int fake_send(int fd, const void *data, size_t n, int flags);
static int fake_recv(int fd, void *data, size_t n, int flags);
static int fake_shutdown(int fd, int how);
static bool wifi_connected(void);
static bool wifi_setup_active(void);
static bool wifi_ipv4_on_link(uint32_t local, uint32_t peer);
static bool access_control_allows_usbip(const struct sockaddr_storage *peer,
                                        const struct sockaddr_storage *local);

#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
static TickType_t xTaskGetTickCount(void);
static void vTaskDelay(TickType_t ticks);

// The proxy's 9100 side and stream buffer are faked; the session/proxy logic
// under test still uses the production read_exact/proxy_write paths.
#define SOCK_STREAM 1
typedef void *StreamBufferHandle_t;
static uint16_t fake_htons(uint16_t v);
static uint32_t fake_inet_addr(const char *s);
static int fake_socket(int domain, int type, int protocol);
static int fake_connect(int fd, const void *addr, int len);
static int fake_close(int fd);
#define socket fake_socket
#define connect(fd, addr, len) fake_connect((fd), (const void *)(addr), (len))
#define close fake_close
#define htons(v) fake_htons(v)
#define inet_addr(s) fake_inet_addr(s)
static size_t fake_stream_send(StreamBufferHandle_t sb, const void *data, size_t len, TickType_t wait);
static size_t fake_stream_receive(StreamBufferHandle_t sb, void *data, size_t len, TickType_t wait);
static void fake_stream_reset(StreamBufferHandle_t sb);
#define xStreamBufferSend fake_stream_send
#define xStreamBufferReceive fake_stream_receive
#define xStreamBufferReset fake_stream_reset

#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
static void *heap_caps_malloc(size_t n, unsigned caps);
static void heap_caps_free(void *p);

typedef int esp_err_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_NO_MEM };
typedef void *usb_host_client_handle_t;
typedef void *usb_device_handle_t;
typedef struct {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerial, bNumConfigurations;
} __attribute__((packed)) usb_device_desc_t;
typedef struct {
    uint8_t bLength, bDescriptorType;
    uint16_t wTotalLength;
    uint8_t bNumInterfaces, bConfigurationValue, iConfiguration, bmAttributes, bMaxPower;
} __attribute__((packed)) usb_config_desc_t;
typedef struct {
    int speed;
    struct { usb_device_handle_t dev_hdl; } parent;
    uint8_t bMaxPacketSize0;
} usb_device_info_t;
typedef struct {
    uint16_t vid, pid;
    char manufacturer[48], product[48], serial[48], device_id[384];
    bool bidirectional, raw_stream, ipp_usb;
} usb_printer_info_t;
static bool usb_printer_get_info(usb_printer_info_t *out);
// Scanner passthrough boundary used by the production proxy; the host test
// defines these after including usbip_server.c.
typedef bool (*usb_job_stop_fn)(void *ctx);
#define USB_SCAN_MAX_READ (127 * 64)
static esp_err_t usb_scanner_begin_wait(usb_job_stop_fn stop, void *ctx);
static bool usb_scanner_is_brother(void);
static int usb_scanner_brother_session(uint8_t request, uint8_t reply[5]);
static void usb_scanner_end(void);
static int usb_scanner_write(const uint8_t *data, size_t len, uint32_t timeout_ms);
static int usb_scanner_read(uint8_t *buf, size_t len, uint32_t timeout_ms);
static int usb_scanner_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms);
static esp_err_t usb_printer_scanner_control(uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                                             uint16_t wIndex, uint8_t *data, uint16_t len, size_t *actual);
static void usb_printer_proxy_endpoints(uint8_t *printer_out, uint8_t *printer_in,
                                        uint8_t *scanner_out, uint8_t *scanner_in, uint8_t *scanner_intr,
                                        uint8_t *printer_intr);
static int usb_printer_read_interrupt(uint8_t *buf, size_t len, uint32_t timeout_ms);
static esp_err_t usb_printer_get_string(uint8_t index, uint16_t langid, uint8_t *out, size_t cap, size_t *len);
static bool usb_printer_cached_port_status(uint8_t *status);
static size_t usb_printer_usbip_rx_take(uint8_t *dst, size_t cap);
enum { USB_SPEED_FULL, USB_HOST_CLIENT_EVENT_NEW_DEV, USB_HOST_CLIENT_EVENT_DEV_GONE };
typedef struct {
    int event;
    struct { uint8_t address; } new_dev;
    struct { usb_device_handle_t dev_hdl; } dev_gone;
} usb_host_client_event_msg_t;

typedef enum {
    USB_TRANSFER_STATUS_COMPLETED, USB_TRANSFER_STATUS_TIMED_OUT, USB_TRANSFER_STATUS_STALL,
    USB_TRANSFER_STATUS_NO_DEVICE, USB_TRANSFER_STATUS_OVERFLOW, USB_TRANSFER_STATUS_CANCELED,
} usb_transfer_status_t;
typedef struct usb_transfer usb_transfer_t;
struct usb_transfer {
    usb_transfer_status_t status;
    uint8_t *data_buffer, bEndpointAddress;
    int num_bytes, actual_num_bytes;
    unsigned flags;
    usb_device_handle_t device_handle;
    void (*callback)(usb_transfer_t *x);
    void *context;
};
#define USB_TRANSFER_FLAG_ZERO_PACK 1
#define USB_HOST_RESET_ENDPOINT_PID_SUPPORTED 1
static esp_err_t usb_host_device_open(usb_host_client_handle_t c, uint8_t addr, usb_device_handle_t *d);
static esp_err_t usb_host_device_close(usb_host_client_handle_t c, usb_device_handle_t d);
static esp_err_t usb_host_get_device_descriptor(usb_device_handle_t d, const usb_device_desc_t **out);
static esp_err_t usb_host_get_active_config_descriptor(usb_device_handle_t d, const usb_config_desc_t **out);
static esp_err_t usb_host_device_info(usb_device_handle_t d, usb_device_info_t *out);
static esp_err_t usb_host_interface_claim(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t num, uint8_t alt);
static esp_err_t usb_host_interface_release(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t num);
static esp_err_t usb_host_endpoint_halt(usb_device_handle_t d, uint8_t ep);
static esp_err_t usb_host_endpoint_flush(usb_device_handle_t d, uint8_t ep);
static esp_err_t usb_host_endpoint_clear(usb_device_handle_t d, uint8_t ep);
static esp_err_t usb_host_endpoint_reset_data_toggle(usb_device_handle_t d, uint8_t ep);
static esp_err_t usb_host_lib_set_root_port_power(bool on);
static esp_err_t usb_host_client_handle_events(usb_host_client_handle_t c, TickType_t wait);
static esp_err_t usb_host_transfer_alloc(size_t n, int iso, usb_transfer_t **out);
static esp_err_t usb_host_transfer_free(usb_transfer_t *x);
static esp_err_t usb_host_transfer_submit(usb_transfer_t *x);
static esp_err_t usb_host_transfer_submit_control(usb_host_client_handle_t c, usb_transfer_t *x);
