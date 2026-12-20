// Host test for the deferred lightmap queue: several requests at once, worker order,
// one native attempt after completion, wait limit, full queue and expiry.
#include "gangstar_stream_queue.h"
#include <assert.h>
#include <stdio.h>

static RioStreamJob jobs[RIO_STREAM_JOBS];
int main(void) {
    int queued = 0;
    // A district crossing: several lightmaps requested together are all deferred.
    for (unsigned i = 0; i < 5; ++i) { assert(rio_stream_request(jobs, 1000 + i, 2796344, "district_lightmap", 10 + i, &queued)); assert(queued); }
    // Repeated requests while waiting keep deferring and queue nothing new.
    assert(rio_stream_request(jobs, 1003, 2796344, "district_lightmap", 100, &queued) && !queued);
    // The worker takes them oldest first.
    int a = rio_stream_take(jobs), b = rio_stream_take(jobs);
    assert(jobs[a].offset == 1000 && jobs[b].offset == 1001 && jobs[a].state == RIO_STREAM_READING);
    // Done: exactly one native attempt; later requests stay native (no retry loop).
    jobs[a].state = RIO_STREAM_DONE;
    assert(!rio_stream_request(jobs, 1000, 2796344, "district_lightmap", 200, &queued) && !queued);
    assert(jobs[a].state == RIO_STREAM_CONSUMED);
    assert(!rio_stream_request(jobs, 1000, 2796344, "district_lightmap", 201, &queued) && !queued);
    // Failed: same, never a loop of deferrals.
    jobs[b].state = RIO_STREAM_FAILED;
    assert(!rio_stream_request(jobs, 1001, 2796344, "district_lightmap", 200, &queued) && jobs[b].state == RIO_STREAM_CONSUMED);
    assert(!rio_stream_request(jobs, 1001, 2796344, "district_lightmap", 202, &queued) && !queued);
    // Consumed jobs expire, after which the lightmap may be deferred again.
    rio_stream_expire(jobs, jobs[b].began + 2u * RIO_STREAM_WAIT_US + 1);   // b is the younger one
    assert(jobs[a].state == RIO_STREAM_FREE && jobs[b].state == RIO_STREAM_FREE);
    // Waiting longer than the limit lets the engine load it (the job keeps running).
    assert(!rio_stream_request(jobs, 1004, 2796344, "district_lightmap", 14 + RIO_STREAM_WAIT_US, &queued) && !queued);
    // A full queue leaves new requests to the engine.
    for (unsigned i = 0; i < RIO_STREAM_JOBS; ++i) rio_stream_request(jobs, 5000 + i, 2796344, "more", 300, &queued);
    unsigned used = 0; for (unsigned i = 0; i < RIO_STREAM_JOBS; ++i) used += jobs[i].state != RIO_STREAM_FREE;
    assert(used == RIO_STREAM_JOBS);
    assert(!rio_stream_request(jobs, 9999, 2796344, "late", 301, &queued) && !queued);
    // Finished jobs nobody asks about again are released after twice the wait limit.
    int c = rio_stream_take(jobs); jobs[c].state = RIO_STREAM_DONE;
    rio_stream_expire(jobs, jobs[c].began + 2u * RIO_STREAM_WAIT_US + 1);
    assert(jobs[c].state == RIO_STREAM_FREE);
    // Long names are truncated safely.
    char longname[400]; memset(longname, 'x', sizeof(longname) - 1); longname[399] = 0;
    assert(rio_stream_request(jobs, 7777, 1, longname, 400, &queued) && queued);
    puts("Lightmap stream queue: concurrent deferrals, oldest-first worker order, one native attempt then no retry loop until expiry, wait limit, full queue and expiry passed");
}
