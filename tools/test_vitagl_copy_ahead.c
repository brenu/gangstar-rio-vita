// Read-ahead vertex copy: every length and alignment, against memcpy, with guarded edges.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../lib/vitagl/source/utils/copy_ahead.h"
int main(void) {
    unsigned n = 0; srand(3);
    for (unsigned round = 0; round < 24000; ++round) {
        const size_t bytes = round < 9600 ? round / 16 : (size_t)rand() % 65537, shift = round % 16;
        uint8_t *from, *to, *want; assert(!posix_memalign((void **)&from, 16, bytes + shift + 1) && !posix_memalign((void **)&to, 16, bytes + 64));
        assert((want = malloc(bytes + 64)));
        for (size_t i = 0; i < bytes + shift; ++i) from[i] = (uint8_t)rand();
        memset(to, 0xa5, bytes + 64); memset(want, 0xa5, bytes + 64);
        memcpy(want + shift, from + shift, bytes); rio_copy_ahead(to + shift, from + shift, bytes);
        assert(!memcmp(to, want, bytes + 64)); ++n;
        free(from); free(to); free(want);
    }
    printf("read-ahead vertex copy: %u copies identical to memcpy, nothing written outside\n", n);
}
