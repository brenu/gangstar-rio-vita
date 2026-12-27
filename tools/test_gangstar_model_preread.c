// Every archive block a file covers must be touched, wherever the file starts.
#include "gangstar_model_preread.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    const long block = RIO_CACHE_BLOCK_SIZE; unsigned cases = 0;
    const long sizes[] = {1, 2, 17195, block - 1, block, block + 1, block + 2, 2 * block, 2 * block + 1, 3 * block + 777, 511 * 1024};
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(*sizes); ++s)
        for (long start = 0; start < block; start += start < 3 || start > block - 4 ? 1 : 997) {
            unsigned char touched[16] = {0}; long at, last = -1; unsigned n = 0;
            for (; (at = rio_preread_position(n, sizes[s])) >= 0; ++n) {
                assert(at < sizes[s] && at > last && n < 16);
                last = at; touched[(start + at) / block] = 1;
            }
            for (long b = start / block; b <= (start + sizes[s] - 1) / block; ++b) assert(touched[b]);
            ++cases;
        }
    assert(rio_preread_position(0, 0) == -1 && rio_preread_position(0, -1) == -1);
    printf("Model pre-read: %u placements, every block covered\n", cases);
}
