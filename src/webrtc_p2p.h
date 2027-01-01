// Portable C WebRTC DataChannel P2P responder (ICE/STUN + DTLS 1.2 + SCTP + DCEP).
// Compiles identically for ESP32-S3 (PSA Crypto + LwIP) and native host GCC (OpenSSL + POSIX).
// Zero idle RAM: all session state is allocated on-demand in PSRAM and freed on close.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct webrtc_p2p webrtc_p2p_t;

typedef struct {
    void *ctx;
    // Called once the DataChannel is open (after DCEP DATA_CHANNEL_OPEN).
    void (*on_open)(void *ctx, webrtc_p2p_t *p);
    // Called on incoming UTF-8 text message (PPID 51), NUL-terminated.
    void (*on_text)(void *ctx, webrtc_p2p_t *p, const char *text, size_t len);
    // Called on incoming binary message (PPID 53). Return 0 to continue, <0 to abort.
    int (*on_binary)(void *ctx, webrtc_p2p_t *p, const uint8_t *data, size_t len);
    // Optional: advertised SCTP receive window (bytes) for backpressure; 0 = default 131072.
    uint32_t (*get_rwnd)(void *ctx);
    // Return true to abort the session.
    bool (*stop)(void *ctx);
    // Optional: override LAN IPv4 address string (e.g. "127.0.0.1" in host tests).
    const char *override_ipv4;
    // Optional: bind a fixed UDP port (0 = ephemeral OS port).
    uint16_t bind_port;
    // Skip external STUN server queries (e.g. localhost host tests).
    bool disable_stun;
} webrtc_p2p_cfg_t;

// Create a P2P session, parse the browser's SDP Offer, gather local/STUN candidates,
// and format the SDP Answer into answer_out. Returns NULL on error.
webrtc_p2p_t *webrtc_p2p_create(const webrtc_p2p_cfg_t *cfg,
                                const char *offer_sdp,
                                char *answer_out,
                                size_t answer_cap);

// Run the UDP/ICE/DTLS/SCTP event loop until closed, stop() returns true,
// connect_timeout_ms expires before DataChannel opens, or idle_timeout_ms expires.
// Returns 0 on clean close/stop, <0 on timeout/protocol error.
int webrtc_p2p_run(webrtc_p2p_t *p, uint32_t connect_timeout_ms, uint32_t idle_timeout_ms);

// Pump pending UDP/ICE/DTLS/SCTP packets and timers for up to wait_ms (0 = non-blocking).
// Returns >=0 (number of packets processed) or <0 on invalid session.
int webrtc_p2p_poll(webrtc_p2p_t *p, uint32_t wait_ms);

// Return true if the remote peer sent DTLS close_notify or SCTP SHUTDOWN.
bool webrtc_p2p_peer_closed(const webrtc_p2p_t *p);

// Send a UTF-8 text message (PPID 51) back to the browser over the open DataChannel.
int webrtc_p2p_send_text(webrtc_p2p_t *p, const char *text, size_t len);

// Request clean loop exit (e.g. from on_text / on_binary once transfer completes).
void webrtc_p2p_request_close(webrtc_p2p_t *p);

// Return from the initial receive loop while keeping the DataChannel usable
// for started, progress, done and the final cloud receipt messages.
void webrtc_p2p_request_handoff(webrtc_p2p_t *p);

// Free all sockets, keys, and PSRAM buffers.
void webrtc_p2p_destroy(webrtc_p2p_t *p);

#ifdef __cplusplus
}
#endif
