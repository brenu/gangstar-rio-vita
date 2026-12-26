#include "gangstar_fast_mod.h"
#include <assert.h>
int main(void) {
    static const uint32_t edges[] = {0, 1, 2, 3, 52, 53, 54, 96, 97, 0x7fffffff, 0x80000000, 0xfffffffe, 0xffffffff};
    RioMod m = {0, 0}; uint32_t x = 12345;
    for (uint32_t d = 1; d < 70000; d += d < 3000 ? 1 : 611) {
        for (unsigned i = 0; i < sizeof(edges) / sizeof(edges[0]); ++i) assert(gangstar_fast_mod(&m, edges[i], d) == edges[i] % d);
        for (int i = 0; i < 200; ++i) { x = x * 1664525u + 1013904223u; assert(gangstar_fast_mod(&m, x, d) == x % d);
            const uint32_t k = x / d * d; assert(gangstar_fast_mod(&m, k, d) == 0); assert(gangstar_fast_mod(&m, k - 1, d) == (k - 1) % d); }
    }
    for (int i = 0; i < 2000000; ++i) { x = x * 1664525u + 1013904223u; const uint32_t d = (x >> 7) | 1, n = x * 2654435761u; assert(gangstar_fast_mod(&m, n, d) == n % d); }
    return 0;
}
