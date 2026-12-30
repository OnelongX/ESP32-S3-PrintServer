// Configurable printer target backend: USB (default) or Network (TCP 9100 / JetDirect).
// Portable POSIX sockets + pthreads; shared between firmware and host tests.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include "airprint.h"
#include "printer_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PRINTER_TARGET_VERSION 1
#define PRINTER_TARGET_DEFAULT_PORT 9100
#define PRINTER_TARGET_DEFAULT_DRIVER "generic-pcl5e"

typedef enum {
    PRINTER_TARGET_USB = 0,
    PRINTER_TARGET_NET = 1,
} printer_target_mode_t;

typedef struct {
    uint8_t version;
    uint8_t mode; // printer_target_mode_t
    uint16_t port;
    char host[64];
    char driver_id[32];
} printer_target_config_t;

typedef struct {
    bool (*is_busy)(void *ctx);
    int (*save)(void *ctx, const printer_target_config_t *cfg); // 0 = ok, < 0 = storage error
    void (*on_change)(void *ctx);
    bool (*is_self_addr)(void *ctx, const struct sockaddr *sa, socklen_t len);
    bool (*authorize)(void *ctx, const char *token);
    bool allow_loopback;
    void *ctx;
} printer_target_hooks_t;

void printer_target_defaults(printer_target_config_t *out);
bool printer_target_validate(const printer_target_config_t *cfg, bool allow_loopback, char *err, size_t err_len);

void printer_target_init(const printer_target_config_t *initial, const printer_target_hooks_t *hooks);
void printer_target_get(printer_target_config_t *out);
bool printer_target_is_net(void);
// Active driver when mode == NET (resolved from cfg.driver_id); NULL when mode == USB.
const printer_driver_t *printer_target_driver(void);

// TCP 9100 transport and probing.
typedef struct {
    char model[96];
    char device_id[256];
    char driver_id[32];
} net_printer_identity_t;

int net_printer_probe(const char *host, uint16_t port, int timeout_ms, char *err, size_t err_len);
// Interactive probe with one wake-up retry for sleeping LAN/Wi-Fi printers.
int net_printer_probe_wake(const char *host, uint16_t port, char *err, size_t err_len);
int net_printer_detect_snmp(const char *host, uint16_t snmp_port, int timeout_ms, net_printer_identity_t *out);
bool net_printer_configured(void);
bool net_printer_job_active(void);
bool net_printer_maintenance_begin(void);
void net_printer_maintenance_end(void);
int net_printer_job_begin(void);
// Use the supplied snapshot without changing the default target.
int net_printer_job_begin_for(const printer_target_config_t *target);
// Cancellable job open with automatic wake-up retries for deep-sleeping network printers.
int net_printer_job_begin_wait(const printer_target_config_t *target,
                               airprint_stop_fn stop, void *stop_ctx);
int net_printer_write(const uint8_t *data, size_t len);
int net_printer_flush(void);
void net_printer_cancel(void);
void net_printer_job_end(bool abort_job);
// Run a short finalizer after I/O has ended, but before the next job can open.
void net_printer_job_end_with_hook(bool abort_job, void (*before_release)(void));

// HTTP (/api/printer-target, /api/printer-target/test) and SSE ("target") handlers.
int printer_target_status_json(void *ctx, char *buf, size_t n);
bool printer_target_http(airprint_http_t *h, const char *method, const char *path);

#ifdef __cplusplus
}
#endif
