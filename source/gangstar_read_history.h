/* Recent archive reads, for diagnosing a bad value the engine read from a file
 * (a streamed LOD mesh read a segment count of 16.7M and crashed, 19 Dec 2026).
 * A fixed ring shared by all threads: each record carries its thread, so the
 * reads of the thread that hit the bad value can be listed afterwards. Records
 * are written without a lock; a dump racing a writer may show one torn entry. */
#ifndef GANGSTAR_READ_HISTORY_H
#define GANGSTAR_READ_HISTORY_H
#include <stdatomic.h>
#include <stdint.h>

#define RIO_READ_HISTORY 512u   // power of two

enum {
    RIO_READ_SHARED = 1,        // shared descriptor: position kept by the port
    RIO_READ_CACHED_POS = 2,    // position taken from the port's cache, not the kernel
    RIO_READ_DEFERRED = 4,      // the kernel cursor advance was deferred
    RIO_READ_PREAD = 8,         // positional read (no cursor)
};
typedef struct {
    uint32_t sequence;          // 0: empty
    int thread, fd, archive;
    uint32_t offset, size;
    int result, error, flags;
} RioReadRecord;
typedef struct {
    atomic_uint next;
    RioReadRecord records[RIO_READ_HISTORY];
} RioReadHistory;

static inline void rio_read_note(RioReadHistory *h, int thread, int fd, int archive, uint64_t offset,
    uint32_t size, int result, int error, int flags) {
    uint32_t sequence = atomic_fetch_add_explicit(&h->next, 1, memory_order_relaxed) + 1;
    RioReadRecord *r = &h->records[sequence & (RIO_READ_HISTORY - 1)];
    r->sequence = 0;
    r->thread = thread; r->fd = fd; r->archive = archive;
    r->offset = offset > UINT32_MAX ? UINT32_MAX : (uint32_t)offset; r->size = size;
    r->result = result; r->error = result < 0 || (uint32_t)result < size ? error : 0; r->flags = flags;
    atomic_thread_fence(memory_order_release);
    r->sequence = sequence;
}

/* The newest `max` records of `thread`, newest first. Returns how many. */
static inline unsigned rio_read_recent(const RioReadHistory *h, int thread, RioReadRecord *out, unsigned max) {
    uint32_t last = atomic_load_explicit(&((RioReadHistory *)h)->next, memory_order_acquire);
    unsigned found = 0;
    for (uint32_t back = 0; back < RIO_READ_HISTORY && found < max && back < last; ++back) {
        uint32_t sequence = last - back;
        const RioReadRecord *r = &h->records[sequence & (RIO_READ_HISTORY - 1)];
        if (r->sequence != sequence || r->thread != thread) continue;   // overwritten, torn or another thread
        out[found++] = *r;
    }
    return found;
}
#endif
