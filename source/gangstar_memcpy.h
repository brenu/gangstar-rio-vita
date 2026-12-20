/* Small-copy memcpy for the game library (GANGSTAR_FAST_SMALL_MEMCPY).
 *
 * The game library's memcpy and __aeabi_memcpy* imports go to sceClibMemcpy.
 * Register samples at a busy spot put most of its main-thread time in small
 * copies: the 65-byte matrix copy overrideVertexStreams makes for every vertex
 * stream it bakes into a draw batch, material parameter copies, and the like.
 * Each of those pays for the import stub and the library's general set-up.
 *
 * Copies of RIO_SMALL_COPY_MAX bytes or less are done inline here, 16 bytes at
 * a time (NEON on the Vita), then 8, 4, 2 and 1. Larger copies still go to
 * sceClibMemcpy. Copies run forward, like any memcpy; overlapping buffers stay
 * undefined, as the C library's contract says. */
#ifndef GANGSTAR_MEMCPY_H
#define GANGSTAR_MEMCPY_H
#include <stddef.h>
#include <stdint.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#ifndef RIO_SMALL_COPY_MAX
#define RIO_SMALL_COPY_MAX 128u
#endif

// Fixed-size moves through locals: the compiler emits plain (unaligned-safe) loads and stores.
#define RIO_COPY_FIXED(dst, src, bytes) do { unsigned char rio_t_[bytes]; \
    __builtin_memcpy(rio_t_, (src), (bytes)); __builtin_memcpy((dst), rio_t_, (bytes)); } while (0)

static inline void rio_small_copy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n >= 16) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        vst1q_u8(d, vld1q_u8(s));
#else
        RIO_COPY_FIXED(d, s, 16);
#endif
        d += 16; s += 16; n -= 16;
    }
    if (n & 8) { RIO_COPY_FIXED(d, s, 8); d += 8; s += 8; }
    if (n & 4) { RIO_COPY_FIXED(d, s, 4); d += 4; s += 4; }
    if (n & 2) { RIO_COPY_FIXED(d, s, 2); d += 2; s += 2; }
    if (n & 1) *d = *s;
}
#endif
