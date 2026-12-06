/* Host-tested sharing policy. Pull-based grants and completions belong to one
 * event loop. No physical USB, timeout recovery, or driver emulation here. */
#include "mfc7360_share.h"

static bool remote(mfc7360_job_t kind)
{
    return kind == MFC7360_REMOTE_PRINT || kind == MFC7360_REMOTE_SCAN;
}

static bool same(mfc7360_ticket_t a, mfc7360_ticket_t b)
{
    return a.id && a.id == b.id && a.generation == b.generation;
}

static mfc7360_ticket_t ticket(mfc7360_share_t *s)
{
    if (s->sequence == UINT64_MAX) return (mfc7360_ticket_t){0};
    return (mfc7360_ticket_t){++s->sequence, s->generation};
}

static void remove_waiter(mfc7360_share_t *s, unsigned i)
{
    for (; i + 1 < s->count; ++i) s->waiting[i] = s->waiting[i + 1];
    s->waiting[--s->count] = (mfc7360_waiter_t){0};
}

static void expire(mfc7360_share_t *s, uint64_t now)
{
    for (unsigned i = s->count; i > 0; --i)
        if (s->waiting[i-1].deadline <= now) remove_waiter(s, i-1);
}

static void start(mfc7360_share_t *s, mfc7360_waiter_t job)
{
    s->active = job;
    s->canceled = s->touched = s->framed_end = s->remote_out_committed = false;
    s->committed = (mfc7360_boundary_t){0};
}

static void quarantine(mfc7360_share_t *s)
{
    s->quarantined = true;
    while (s->count) remove_waiter(s, s->count - 1);
}

bool mfc7360_share_attach(mfc7360_share_t *s, uint16_t vid, uint16_t pid)
{
    if (s->attached || s->inflight.id || s->generation == UINT64_MAX ||
        vid != 0x04f9 || pid != 0x024d) return false;
    ++s->generation;
    s->attached = true;
    s->quarantined = false;
    return true;
}

void mfc7360_share_detach(mfc7360_share_t *s)
{
    s->attached = false;
    s->session = 0;
    s->active = (mfc7360_waiter_t){0};
    while (s->count) remove_waiter(s, s->count - 1);
    /* A pending callback still owns its transfer. Do not clear its token. */
}

uint64_t mfc7360_share_mount(mfc7360_share_t *s, uint64_t now_ms)
{
    if (!s->attached || s->session || s->quarantined ||
        (s->active.token.id && s->active.kind == MFC7360_MAINTENANCE)) return 0;
    expire(s, now_ms);
    /* Do not let a mount jump in front of maintenance and invalidate a grant. */
    for (unsigned i = 0; i < s->count; ++i)
        if (s->waiting[i].kind == MFC7360_MAINTENANCE) return 0;
    return s->session = ticket(s).id;
}

bool mfc7360_share_unmount(mfc7360_share_t *s, uint64_t session)
{
    if (!session || session != s->session) return false;
    if (s->active.token.id && s->active.session == session)
        mfc7360_share_cancel(s, s->active.token, session);
    for (unsigned i = s->count; i > 0; --i)
        if (s->waiting[i-1].session == session) remove_waiter(s, i-1);
    s->session = 0;
    return true;
}

mfc7360_ticket_t mfc7360_share_request(mfc7360_share_t *s, mfc7360_job_t kind,
    uint64_t session, uint64_t now_ms, uint64_t wait_ms)
{
    const mfc7360_ticket_t none = {0};
    if (!s->attached || s->quarantined || (unsigned)kind > MFC7360_MAINTENANCE ||
        (remote(kind) ? !session || session != s->session : session != 0) ||
        (kind == MFC7360_MAINTENANCE && s->session)) return none;
    expire(s, now_ms);
    if (!wait_ms ? s->count || s->active.token.id || s->inflight.id : s->count == MFC7360_SHARE_WAITERS)
        return none;
    mfc7360_waiter_t job = {.token = ticket(s), .session = session, .kind = kind};
    if (!job.token.id) return none;
    if (!wait_ms) {
        start(s, job);
    } else {
        if (wait_ms > MFC7360_SHARE_WAIT_MS) wait_ms = MFC7360_SHARE_WAIT_MS;
        job.deadline = now_ms > UINT64_MAX - wait_ms ? UINT64_MAX : now_ms + wait_ms;
        s->waiting[s->count++] = job;
    }
    return job.token;
}

bool mfc7360_share_grant(mfc7360_share_t *s, mfc7360_ticket_t job, uint64_t now_ms)
{
    if (!s->attached || s->quarantined) return false;
    expire(s, now_ms);
    if (same(s->active.token, job)) return !s->canceled;
    if (s->active.token.id || s->inflight.id || !s->count || !same(s->waiting[0].token, job)) return false;
    start(s, s->waiting[0]);
    remove_waiter(s, 0);
    return true;
}

bool mfc7360_share_cancel(mfc7360_share_t *s, mfc7360_ticket_t job, uint64_t session)
{
    if (same(s->active.token, job) && s->active.session == session) {
        if (s->touched || s->inflight.id) {
            s->canceled = true;
            quarantine(s);
        } else {
            s->active = (mfc7360_waiter_t){0};
        }
        return true;
    }
    for (unsigned i = 0; i < s->count; ++i) {
        if (same(s->waiting[i].token, job) && s->waiting[i].session == session) {
            remove_waiter(s, i);
            return true;
        }
    }
    return false;
}

static bool io_matches(mfc7360_job_t kind, mfc7360_io_t io)
{
    switch (kind) {
    case MFC7360_LOCAL_PRINT:
    case MFC7360_REMOTE_PRINT: return io == MFC7360_PRINT_OUT || io == MFC7360_PRINT_IN;
    case MFC7360_LOCAL_SCAN:
    case MFC7360_REMOTE_SCAN: return io == MFC7360_SCAN_OUT || io == MFC7360_SCAN_IN;
    case MFC7360_MAINTENANCE: return io == MFC7360_MAINT_OUT || io == MFC7360_MAINT_IN;
    }
    return false;
}

size_t mfc7360_share_submit(mfc7360_share_t *s, mfc7360_ticket_t job, mfc7360_io_t io,
    const uint8_t *data, size_t n, mfc7360_ticket_t *transfer)
{
    *transfer = (mfc7360_ticket_t){0};
    if (!s->attached || s->quarantined || s->canceled || s->inflight.id || !n || n > MFC7360_SHARE_MAX_IO ||
        !same(s->active.token, job) || !io_matches(s->active.kind, io)) return 0;
    bool out = io == MFC7360_PRINT_OUT || io == MFC7360_SCAN_OUT || io == MFC7360_MAINT_OUT;
    if (out && !data) return 0;
    bool track = s->active.kind == MFC7360_REMOTE_PRINT && io == MFC7360_PRINT_OUT;
    bool end = false;
    if (s->active.kind == MFC7360_REMOTE_PRINT && io == MFC7360_PRINT_IN && !s->remote_out_committed) return 0;
    if (track) {
        if (s->framed_end) return 0;
        s->pending = s->committed;
        mfc7360_boundary_result_t result = mfc7360_boundary_feed(&s->pending, data, n, &n);
        if (result == MFC7360_UNKNOWN || !n) {
            quarantine(s);
            return 0;
        }
        end = result == MFC7360_END;
    }
    *transfer = ticket(s);
    if (!transfer->id) return 0;
    s->inflight = *transfer;
    s->inflight_len = n;
    s->exact_io = out;
    s->pending_out = track;
    s->pending_end = end;
    s->touched = true;
    return n;
}

bool mfc7360_share_complete(mfc7360_share_t *s, mfc7360_ticket_t transfer, bool ok, size_t bytes)
{
    if (!same(s->inflight, transfer)) return false;
    s->inflight = (mfc7360_ticket_t){0};
    if (!s->attached || s->canceled || s->quarantined) return false;
    if (!ok || bytes > s->inflight_len || (s->exact_io && bytes != s->inflight_len)) {
        quarantine(s);
        return false;
    }
    if (s->pending_out) {
        s->committed = s->pending;
        s->framed_end = s->pending_end;
        s->remote_out_committed = true;
    }
    return true;
}

bool mfc7360_share_finish(mfc7360_share_t *s, mfc7360_ticket_t job, bool clean)
{
    if (!s->attached || s->quarantined || s->canceled || !same(s->active.token, job)) return false;
    if (!clean) {
        quarantine(s);
        return false;
    }
    if (s->inflight.id || (s->active.kind == MFC7360_REMOTE_PRINT && !s->framed_end)) return false;
    s->active = (mfc7360_waiter_t){0};
    return true;
}
