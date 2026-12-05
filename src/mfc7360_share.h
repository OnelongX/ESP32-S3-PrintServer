#pragma once

#include "mfc7360_boundary.h"
#include <stdbool.h>

#define MFC7360_SHARE_WAITERS 3
#define MFC7360_SHARE_WAIT_MS UINT64_C(90000)
#define MFC7360_SHARE_MAX_IO (64u * 1024u)

typedef enum {
    MFC7360_LOCAL_PRINT, MFC7360_REMOTE_PRINT, MFC7360_LOCAL_SCAN,
    MFC7360_REMOTE_SCAN, MFC7360_MAINTENANCE,
} mfc7360_job_t;

typedef enum { MFC7360_PRINT_OUT, MFC7360_PRINT_IN, MFC7360_SCAN_OUT, MFC7360_SCAN_IN,
               MFC7360_MAINT_OUT, MFC7360_MAINT_IN } mfc7360_io_t;

typedef struct { uint64_t id, generation; } mfc7360_ticket_t;
typedef struct {
    mfc7360_ticket_t token;
    uint64_t session, deadline;
    mfc7360_job_t kind;
} mfc7360_waiter_t;

/* Single-task state, initially zeroed. Tickets are opaque to callers. */
typedef struct {
    uint64_t sequence, generation, session;
    bool attached, quarantined, canceled, touched, framed_end, remote_out_committed;
    unsigned count;
    mfc7360_waiter_t active, waiting[MFC7360_SHARE_WAITERS];
    mfc7360_ticket_t inflight;
    size_t inflight_len;
    bool exact_io, pending_out, pending_end;
    mfc7360_boundary_t committed, pending;
} mfc7360_share_t;

bool mfc7360_share_attach(mfc7360_share_t *s, uint16_t vid, uint16_t pid);
void mfc7360_share_detach(mfc7360_share_t *s);
uint64_t mfc7360_share_mount(mfc7360_share_t *s, uint64_t now_ms);
bool mfc7360_share_unmount(mfc7360_share_t *s, uint64_t session);
/* now_ms is monotonic. Remote jobs must present their mount ID; local jobs use 0. */
mfc7360_ticket_t mfc7360_share_request(mfc7360_share_t *s, mfc7360_job_t kind,
    uint64_t session, uint64_t now_ms, uint64_t wait_ms);
bool mfc7360_share_grant(mfc7360_share_t *s, mfc7360_ticket_t job, uint64_t now_ms);
bool mfc7360_share_cancel(mfc7360_share_t *s, mfc7360_ticket_t job, uint64_t session);
/* Returns the allowed prefix length and a unique completion token. For remote
 * print OUT, bytes are observed before submission; the transport must submit
 * only the returned prefix and report successful completion or a fault. */
size_t mfc7360_share_submit(mfc7360_share_t *s, mfc7360_ticket_t job, mfc7360_io_t io,
    const uint8_t *data, size_t n, mfc7360_ticket_t *transfer);
/* True means this exact completion may be routed to the submitting job. Short
 * IN may succeed; OUT must complete fully. A stale/canceled completion is dropped. */
bool mfc7360_share_complete(mfc7360_share_t *s, mfc7360_ticket_t transfer,
    bool ok, size_t bytes);
/* clean must be established by a verified adapter (engine/protocol state and
 * reply isolation); successful OUT and a framed end are not enough. Calling
 * with false is not a way to drop a job without recovery. */
bool mfc7360_share_finish(mfc7360_share_t *s, mfc7360_ticket_t job, bool clean);
