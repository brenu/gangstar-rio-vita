/* Queue for deferred high-res lightmap loads (GANGSTAR_STREAM_PREFETCH).
 *
 * The engine's texture stream manager retries a queued high-res lightmap every
 * frame while it keeps showing the low-res one. The port defers that load and
 * prepares the bytes on a worker; the retry after the worker finishes is then a
 * cache hit. With a single job slot, a district crossing (several lightmaps at
 * once) deferred only the first: the rest were read on the frame thread at
 * ~260 ms each (hardware, 1 Dec 2026). This queue holds several requests; the
 * worker prepares them in order. */
#ifndef GANGSTAR_STREAM_QUEUE_H
#define GANGSTAR_STREAM_QUEUE_H
#include <stdint.h>
#include <string.h>

#define RIO_STREAM_JOBS 16u
#define RIO_STREAM_WAIT_US 8000000u   // longest a lightmap stays low-res waiting for the worker
#define RIO_STREAM_NAME 192u

// CONSUMED: done or failed, and the engine already got its one native attempt.
// Further requests go native until the job expires (never loop on a failed or
// evicted admission).
enum { RIO_STREAM_FREE, RIO_STREAM_QUEUED, RIO_STREAM_READING, RIO_STREAM_DONE, RIO_STREAM_FAILED,
    RIO_STREAM_CONSUMED };
typedef struct {
    unsigned offset, size;
    uint64_t began;
    int state;
    char name[RIO_STREAM_NAME];
} RioStreamJob;

/* The engine asks to load this lightmap now. Returns 1 to defer (keep the
 * low-res texture this frame), 0 to let the engine load it. *queued is set when
 * a new job was created (the caller wakes the worker). */
static inline int rio_stream_request(RioStreamJob *jobs, unsigned offset, unsigned size, const char *name,
    uint64_t now, int *queued) {
    *queued = 0;
    for (unsigned i = 0; i < RIO_STREAM_JOBS; ++i) {
        RioStreamJob *j = &jobs[i];
        if (j->state == RIO_STREAM_FREE || j->offset != offset || j->size != size) continue;
        if (j->state == RIO_STREAM_QUEUED || j->state == RIO_STREAM_READING)
            return now - j->began < RIO_STREAM_WAIT_US;   // waited too long: load it now
        // Done or failed: exactly one native attempt (a cache hit when it was retained).
        j->state = RIO_STREAM_CONSUMED;
        return 0;
    }
    for (unsigned i = 0; i < RIO_STREAM_JOBS; ++i) {
        RioStreamJob *j = &jobs[i];
        if (j->state != RIO_STREAM_FREE) continue;
        size_t n = 0; while (n < RIO_STREAM_NAME - 1 && name[n]) ++n;
        j->offset = offset; j->size = size; j->began = now; j->state = RIO_STREAM_QUEUED;
        memcpy(j->name, name, n); j->name[n] = 0;
        *queued = 1;
        return 1;
    }
    return 0;   // queue full: the engine loads it as before
}

// Worker: the oldest queued job (marked READING), or -1.
static inline int rio_stream_take(RioStreamJob *jobs) {
    int best = -1;
    for (unsigned i = 0; i < RIO_STREAM_JOBS; ++i)
        if (jobs[i].state == RIO_STREAM_QUEUED && (best < 0 || jobs[i].began < jobs[best].began)) best = (int)i;
    if (best >= 0) jobs[best].state = RIO_STREAM_READING;
    return best;
}

/* A finished job nobody asks about again (the lightmap left view) would hold
 * its slot forever: release done/failed jobs older than the wait limit. */
static inline void rio_stream_expire(RioStreamJob *jobs, uint64_t now) {
    for (unsigned i = 0; i < RIO_STREAM_JOBS; ++i)
        if ((jobs[i].state == RIO_STREAM_DONE || jobs[i].state == RIO_STREAM_FAILED ||
             jobs[i].state == RIO_STREAM_CONSUMED) &&
            now - jobs[i].began > 2u * RIO_STREAM_WAIT_US) jobs[i].state = RIO_STREAM_FREE;
}
#endif
