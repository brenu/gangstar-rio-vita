/* Small-copy memcpy for the game library: see gangstar_memcpy.h. */
#include "gangstar_memcpy.h"
#include <psp2/kernel/clib.h>

#ifndef GANGSTAR_RELEASE_BUILD
#include "utils/logger.h"
#include <psp2/kernel/processmgr.h>
// Calls and bytes by size class (racy plain counters: statistics only).
static struct { unsigned calls; unsigned long long bytes; } copy_sizes[4];   // <=16, <=64, <=128, larger
#define RIO_COUNT_COPY(n) do { unsigned c_ = (n) <= 16 ? 0 : (n) <= 64 ? 1 : (n) <= RIO_SMALL_COPY_MAX ? 2 : 3; \
    ++copy_sizes[c_].calls; copy_sizes[c_].bytes += (n); } while (0)
#else
#define RIO_COUNT_COPY(n) ((void)0)
#endif

void *gangstar_memcpy(void *dst, const void *src, size_t n) {
    RIO_COUNT_COPY(n);
    if (n > RIO_SMALL_COPY_MAX) return sceClibMemcpy(dst, src, n);
    rio_small_copy(dst, src, n);
    return dst;
}

void gangstar_aeabi_memcpy(void *dst, const void *src, size_t n) {
    RIO_COUNT_COPY(n);
    if (n > RIO_SMALL_COPY_MAX) { sceClibMemcpy(dst, src, n); return; }
    rio_small_copy(dst, src, n);
}

#ifndef GANGSTAR_RELEASE_BUILD
void gangstar_memcpy_report(void) {
    l_info("RIO_MEMCPY le16_calls=%u le16_bytes=%llu le64_calls=%u le64_bytes=%llu le128_calls=%u le128_bytes=%llu "
           "large_calls=%u large_bytes=%llu", copy_sizes[0].calls, copy_sizes[0].bytes, copy_sizes[1].calls,
           copy_sizes[1].bytes, copy_sizes[2].calls, copy_sizes[2].bytes, copy_sizes[3].calls, copy_sizes[3].bytes);
    for (unsigned i = 0; i < 4; ++i) copy_sizes[i].calls = 0, copy_sizes[i].bytes = 0;
}

// Once at startup: time per copy for both paths at the sizes the engine uses most.
void gangstar_memcpy_bench(void) {
    static unsigned char a[512] __attribute__((aligned(16))), b[512] __attribute__((aligned(16)));
    static const unsigned sizes[] = {12, 16, 48, 65, 128};
    const unsigned rounds = 20000;
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); ++k) {
        unsigned n = sizes[k];
        uint64_t t0 = sceKernelGetProcessTimeWide();
        for (unsigned i = 0; i < rounds; ++i) { sceClibMemcpy(a + (i & 7), b + 3, n); __asm__ volatile("" ::: "memory"); }
        uint64_t t1 = sceKernelGetProcessTimeWide();
        for (unsigned i = 0; i < rounds; ++i) { rio_small_copy(a + (i & 7), b + 3, n); __asm__ volatile("" ::: "memory"); }
        uint64_t t2 = sceKernelGetProcessTimeWide();
        l_info("RIO_MEMCPY_BENCH bytes=%u rounds=%u clib_ns=%llu inline_ns=%llu", n, rounds,
            (unsigned long long)((t1 - t0) * 1000 / rounds), (unsigned long long)((t2 - t1) * 1000 / rounds));
    }
}
#endif
