// Configurable scanner target backend: USB (default) or Network (HTTP eSCL / AirScan).
// Portable POSIX sockets + pthreads; shared between firmware and host tests.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include "airprint.h"
#include "pixma_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SCAN_TARGET_VERSION 1
#define SCAN_TARGET_DEFAULT_PORT 80
#define SCAN_TARGET_DEFAULT_ROOT "/eSCL"

typedef enum {
    SCAN_TARGET_USB = 0,
    SCAN_TARGET_NET = 1,
} scan_target_mode_t;

typedef struct {
    uint8_t version;
    uint8_t mode; // scan_target_mode_t
    uint16_t port;
    char host[64];
    char root[32];
} scan_target_config_t;

typedef struct {
    bool (*is_busy)(void *ctx);
    int (*save)(void *ctx, const scan_target_config_t *cfg); // 0 = ok, < 0 = storage error
    void (*on_change)(void *ctx);
    bool (*is_self_addr)(void *ctx, const struct sockaddr *sa, socklen_t len);
    bool (*authorize)(void *ctx, const char *token);
    bool allow_loopback;
    void *ctx;
} scan_target_hooks_t;

void scan_target_defaults(scan_target_config_t *out);
bool scan_target_validate(const scan_target_config_t *cfg, bool allow_loopback, char *err, size_t err_len);

void scan_target_init(const scan_target_config_t *initial, const scan_target_hooks_t *hooks);
void scan_target_get(scan_target_config_t *out);
bool scan_target_is_net(void);
bool net_scan_configured(void);
void net_scan_detected_model(char *out, size_t n);

int net_scan_probe(const char *host, uint16_t port, const char *root, int timeout_ms,
                   char *model, size_t model_len, char *err, size_t err_len);
int net_scan_acquire_jpeg(const pixma_params_t *params, bool gray,
                          int (*emit)(void *u, const uint8_t *data, size_t len), void *emit_u,
                          void (*phase)(void *u, const char *name), void *phase_u,
                          volatile bool *cancel);

// HTTP (/api/scan-target, /api/scan-target/test) and SSE ("scan_target") handlers.
int scan_target_status_json(void *ctx, char *buf, size_t n);
bool scan_target_http(airprint_http_t *h, const char *method, const char *path);

#ifdef __cplusplus
}
#endif
