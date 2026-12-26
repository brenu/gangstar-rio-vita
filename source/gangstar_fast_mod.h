#ifndef GANGSTAR_FAST_MOD_H
#define GANGSTAR_FAST_MOD_H
#include <stdint.h>
/* n % d without a division, for a divisor that rarely changes (hash table sizes). */
typedef struct { uint32_t divisor, inverse; } RioMod;
static inline uint32_t gangstar_fast_mod(RioMod *m, uint32_t n, uint32_t d) {
    if (m->divisor != d) { m->divisor = d; m->inverse = d > 1 ? (uint32_t)(0x100000000ull / d) : 0; }
    if (d <= 1) return 0;
    const uint32_t rest = n - (uint32_t)(((uint64_t)n * m->inverse) >> 32) * d;   // quotient is exact or one short
    return rest >= d ? rest - d : rest;
}
#endif
