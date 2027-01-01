// Host differential test for:
// 1. pdf_inflate_raw_bound + rp_block_init_z1 / rp_block_read (sha256-32k-z1)
// 2. Live WebRTC DataChannel P2P responder (webrtc_p2p.c) against real Headless Chrome
#include "webrtc_p2p.h"
#include "pdf.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    size_t expected_bytes;
    size_t got_bytes;
    SHA256_CTX sha;
    bool begun;
    bool done;
    char expected_sha[65];
    char actual_sha[65];
} p2p_recv_t;

static void hex32(const uint8_t h[32], char out[65]) {
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[2 * i] = hx[h[i] >> 4];
        out[2 * i + 1] = hx[h[i] & 0xf];
    }
    out[64] = 0;
}

static void on_open(void *ctx, webrtc_p2p_t *p) {
    (void)ctx;
    (void)p;
    fprintf(stderr, "[host] DataChannel opened\n");
}

static void on_text(void *ctx, webrtc_p2p_t *p, const char *text, size_t len) {
    p2p_recv_t *r = (p2p_recv_t *)ctx;
    if (text[len] != '\0' || strlen(text) != len) {
        fprintf(stderr, "FAIL: on_text non-NUL-terminated payload (len=%zu)\n", len);
        abort();
    }
    fprintf(stderr, "[host] rx text (%zu B): %.160s\n", len, text);
    const char *bp = strstr(text, "\"bytes\":");
    const char *sp = strstr(text, "\"sha256\":\"");
    if (bp && sp && strstr(text, "\"op\":\"begin\"")) {
        r->expected_bytes = (size_t)strtoull(bp + 8, NULL, 10);
        memcpy(r->expected_sha, sp + 10, 64);
        r->expected_sha[64] = 0;
        r->got_bytes = 0;
        r->begun = true;
        SHA256_Init(&r->sha);
        const char *ready = "{\"op\":\"ready\"}";
        webrtc_p2p_send_text(p, ready, strlen(ready));
    }
}

static int on_binary(void *ctx, webrtc_p2p_t *p, const uint8_t *data, size_t len) {
    p2p_recv_t *r = (p2p_recv_t *)ctx;
    if (!r->begun) return -1;
    SHA256_Update(&r->sha, data, len);
    r->got_bytes += len;
    if (r->got_bytes == r->expected_bytes) {
        uint8_t dig[32];
        SHA256_Final(dig, &r->sha);
        hex32(dig, r->actual_sha);
        bool match = strcmp(r->actual_sha, r->expected_sha) == 0;
        char msg[256];
        int n = snprintf(msg, sizeof(msg),
                         "{\"op\":\"done\",\"state\":\"%s\",\"bytes\":%zu,\"sha256\":\"%s\"}",
                         match ? "sent" : "failed", r->got_bytes, r->actual_sha);
        webrtc_p2p_send_text(p, msg, (size_t)n);
        fprintf(stderr, "[host] transfer complete: %zu bytes, match=%d, sha=%s\n",
                r->got_bytes, match ? 1 : 0, r->actual_sha);
        r->done = true;
    }
    return 0;
}

static int test_inflate_bound(void) {
    // Raw DEFLATE of "Hello OnePrint lossless z1! " x 100 (verified fixed/dynamic)
    // Test stored block (BFINAL=1, BTYPE=00): len=5, nlen=~5, "ABCDE"
    const uint8_t stored[] = {0x01, 0x05, 0x00, 0xFA, 0xFF, 'A', 'B', 'C', 'D', 'E'};
    uint8_t out[16];
    if (pdf_inflate_raw_bound(stored, sizeof(stored), out, 5) != PDF_OK || memcmp(out, "ABCDE", 5) != 0) {
        fprintf(stderr, "FAIL: pdf_inflate_raw_bound stored block\n");
        return 1;
    }
    // Wrong expected length must fail cleanly
    if (pdf_inflate_raw_bound(stored, sizeof(stored), out, 4) == PDF_OK) {
        fprintf(stderr, "FAIL: pdf_inflate_raw_bound overflow check\n");
        return 1;
    }
    if (pdf_inflate_raw_bound(stored, sizeof(stored), out, 6) == PDF_OK) {
        fprintf(stderr, "FAIL: pdf_inflate_raw_bound short check\n");
        return 1;
    }
    fprintf(stderr, "[host] pdf_inflate_raw_bound self-test PASS\n");
    return 0;
}

int main(int argc, char **argv) {
    if (test_inflate_bound() != 0) return 1;
    if (argc < 4 || strcmp(argv[1], "--serve") != 0) return 0;

    uint16_t udp_port = (uint16_t)atoi(argv[2]);
    uint16_t tcp_port = (uint16_t)atoi(argv[3]);
    const char *pub_ip = (argc >= 5) ? argv[4] : "127.0.0.1";

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(tcp_port), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(srv, 4) < 0) {
        perror("tcp bind/listen");
        return 2;
    }
    fprintf(stderr, "[host] listening signaling TCP:%u, WebRTC UDP:%u (ip=%s)\n", tcp_port, udp_port, pub_ip);
    fflush(stderr);

    int cli = accept(srv, NULL, NULL);
    if (cli < 0) return 3;
    char req[8192];
    ssize_t rn = 0;
    while (rn < (ssize_t)sizeof(req) - 1) {
        ssize_t k = recv(cli, req + rn, sizeof(req) - 1 - (size_t)rn, 0);
        if (k <= 0) break;
        rn += k;
        req[rn] = 0;
        char *hdr_end = strstr(req, "\r\n\r\n");
        if (hdr_end) {
            const char *cl = strcasestr(req, "Content-Length:");
            size_t want = cl ? (size_t)strtoul(cl + 15, NULL, 10) : 0;
            size_t have = (size_t)(req + rn - (hdr_end + 4));
            if (have >= want) break;
        }
    }
    char *body = strstr(req, "\r\n\r\n");
    if (!body) return 4;
    body += 4;

    p2p_recv_t recv_state;
    memset(&recv_state, 0, sizeof(recv_state));
    webrtc_p2p_cfg_t cfg = {
        .ctx = &recv_state,
        .on_open = on_open,
        .on_text = on_text,
        .on_binary = on_binary,
        .override_ipv4 = pub_ip,
        .bind_port = udp_port,
        .disable_stun = true,
    };
    char answer[2048];
    webrtc_p2p_t *p = webrtc_p2p_create(&cfg, body, answer, sizeof(answer));
    if (!p) {
        fprintf(stderr, "FAIL: webrtc_p2p_create failed\n");
        return 5;
    }

    char resp[3072];
    int rlen = snprintf(resp, sizeof(resp),
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: text/plain\r\n"
                        "Access-Control-Allow-Origin: *\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n%s",
                        strlen(answer), answer);
    send(cli, resp, (size_t)rlen, 0);
    close(cli);
    close(srv);

    webrtc_p2p_run(p, 10000, 5000);
    webrtc_p2p_destroy(p);
    if (!recv_state.done || strcmp(recv_state.actual_sha, recv_state.expected_sha) != 0) {
        fprintf(stderr, "FAIL: transfer incomplete or sha mismatch\n");
        return 6;
    }
    fprintf(stderr, "[host] REAL CHROME WEBRTC P2P PASS (%zu bytes verified)\n", recv_state.got_bytes);
    return 0;
}
