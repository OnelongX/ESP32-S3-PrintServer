#include "shared_buf.h"

#include <pthread.h>

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *s_data;
static size_t s_size;
static bool s_owned;              // s_data came from s_alloc and is ours to free
static sbuf_alloc_fn s_alloc;     // on-demand mode
static sbuf_free_fn s_free;
static void *s_alloc_ctx;
static sbuf_user_t s_writer;      // holds write access
static sbuf_user_t s_owner;       // whose content the buffer holds
static size_t s_len, s_limit;
static int s_readers;

// Drops the content and gives an on-demand buffer back. The caller holds the
// lock and knows that nobody writes or reads.
static void drop_locked(void)
{
    if (s_owned && s_data && s_free)
        s_free(s_data, s_alloc_ctx);
    s_data = NULL;
    s_size = 0;
    s_owned = false;
    s_owner = SBUF_NONE;
    s_len = 0;
}

void sbuf_init(uint8_t *data, size_t size)
{
    pthread_mutex_lock(&s_lock);
    drop_locked();
    s_alloc = NULL;
    s_free = NULL;
    s_alloc_ctx = NULL;
    s_data = data;
    s_size = data ? size : 0;
    s_writer = SBUF_NONE;
    pthread_mutex_unlock(&s_lock);
}

void sbuf_set_allocator(sbuf_alloc_fn alloc, sbuf_free_fn free_fn, void *ctx)
{
    pthread_mutex_lock(&s_lock);
    drop_locked();
    s_writer = SBUF_NONE;
    s_alloc = alloc;
    s_free = free_fn;
    s_alloc_ctx = ctx;
    pthread_mutex_unlock(&s_lock);
}

size_t sbuf_size(void)
{
    pthread_mutex_lock(&s_lock);
    size_t n = s_size;
    pthread_mutex_unlock(&s_lock);
    return n;
}

uint8_t *sbuf_acquire(sbuf_user_t user, size_t *size)
{
    return sbuf_acquire_sized(user, 0, size);
}

uint8_t *sbuf_acquire_sized(sbuf_user_t user, size_t want, size_t *size)
{
    if (!size) return NULL;
    *size = 0;
    if (user != SBUF_SCAN && user != SBUF_PRINT) return NULL;
    pthread_mutex_lock(&s_lock);
    if (s_writer != SBUF_NONE || s_readers > 0) {
        pthread_mutex_unlock(&s_lock);
        return NULL;
    }
    if (s_alloc) {
        // A fresh block for every user: kept content never pins memory.
        drop_locked();
        size_t got = 0;
        uint8_t *p = s_alloc(want, &got, s_alloc_ctx);
        if (!p || !got || (want && got != want)) {
            if (p && s_free) s_free(p, s_alloc_ctx);
            pthread_mutex_unlock(&s_lock);
            return NULL;
        }
        s_data = p;
        s_size = got;
        s_owned = true;
    } else if (!s_data || want > s_size) {
        pthread_mutex_unlock(&s_lock);
        return NULL;
    }
    s_limit = want ? want : s_size;
    s_writer = user;
    s_owner = SBUF_NONE;
    s_len = 0;
    uint8_t *p = s_data;
    *size = want ? want : s_size;
    pthread_mutex_unlock(&s_lock);
    return p;
}

void sbuf_release(sbuf_user_t user, size_t content_len)
{
    pthread_mutex_lock(&s_lock);
    if (user != SBUF_NONE && s_writer == user) {
        if (content_len > s_limit) content_len = 0;
        s_writer = SBUF_NONE;
        s_owner = content_len ? user : SBUF_NONE;
        s_len = content_len;
        // A streamed or failed scan has no content. Only relinquish a
        // dynamic allocation, never the caller's reusable fixed buffer.
        if (!content_len && s_owned)
            drop_locked();
    }
    pthread_mutex_unlock(&s_lock);
}

const uint8_t *sbuf_read_begin(sbuf_user_t user, size_t *len)
{
    pthread_mutex_lock(&s_lock);
    if (len && s_writer == SBUF_NONE && s_owner == user && s_len) {
        s_readers++;
        const uint8_t *p = s_data;
        *len = s_len;
        pthread_mutex_unlock(&s_lock);
        return p;
    }
    pthread_mutex_unlock(&s_lock);
    return NULL;
}

void sbuf_read_end(void)
{
    pthread_mutex_lock(&s_lock);
    if (s_readers > 0)
        s_readers--;
    pthread_mutex_unlock(&s_lock);
}

size_t sbuf_content(sbuf_user_t user)
{
    pthread_mutex_lock(&s_lock);
    size_t n = s_writer == SBUF_NONE && s_owner == user ? s_len : 0;
    pthread_mutex_unlock(&s_lock);
    return n;
}

bool sbuf_drop_kept(void)
{
    pthread_mutex_lock(&s_lock);
    bool freed = false;
    if (s_writer == SBUF_NONE && s_readers == 0 && s_data) {
        freed = s_owned;
        if (s_owned) drop_locked();
        else { s_owner = SBUF_NONE; s_len = 0; }
    }
    pthread_mutex_unlock(&s_lock);
    return freed;
}