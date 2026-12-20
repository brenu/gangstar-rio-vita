// Host test for the recent-read history: per-thread filtering, newest first,
// wraparound, failure errno kept only for failed or short reads.
#include "gangstar_read_history.h"
#include <assert.h>
#include <stdio.h>

static RioReadHistory h;
int main(void) {
    RioReadRecord out[16];
    assert(rio_read_recent(&h, 1, out, 16) == 0);
    rio_read_note(&h, 1, 10, 0, 100, 4, 4, 5, RIO_READ_CACHED_POS);     // full read: errno dropped
    rio_read_note(&h, 2, 11, 0, 200, 8, -1, 5, 0);                     // other thread, failed
    rio_read_note(&h, 1, 10, 0, 104, 4, 1, 5, RIO_READ_DEFERRED);       // short read keeps errno
    unsigned n = rio_read_recent(&h, 1, out, 16);
    assert(n == 2 && out[0].offset == 104 && out[0].error == 5 && out[0].flags == RIO_READ_DEFERRED);
    assert(out[1].offset == 100 && out[1].error == 0);
    assert(rio_read_recent(&h, 2, out, 16) == 1 && out[0].result == -1 && out[0].error == 5);
    // Wraparound: only the newest RIO_READ_HISTORY records survive, newest first, capped by max.
    for (unsigned i = 0; i < 3 * RIO_READ_HISTORY; ++i) rio_read_note(&h, 3, 1, 1, i, 1, 1, 0, RIO_READ_PREAD);
    n = rio_read_recent(&h, 3, out, 16);
    assert(n == 16 && out[0].offset == 3 * RIO_READ_HISTORY - 1 && out[15].offset == 3 * RIO_READ_HISTORY - 16);
    assert(rio_read_recent(&h, 1, out, 16) == 0);   // thread 1's records were overwritten
    // Offsets past 4 GiB saturate instead of wrapping.
    rio_read_note(&h, 4, 1, 0, UINT64_C(0x100000010), 4, 4, 0, 0);
    assert(rio_read_recent(&h, 4, out, 1) == 1 && out[0].offset == UINT32_MAX);
    puts("Read history: per-thread filtering, newest first, wraparound, short-read errno and offset saturation passed");
}
