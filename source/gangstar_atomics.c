/* The engine's reference counting uses libgcc's Android __sync helpers, which
 * loop around the kernel cmpxchg helper (0xffff0fc0, redirected by the port to
 * __atomic_cmpxchg): ~4.9% of the frame thread while driving (profile 27 Nov
 * 2026), mostly __sync_add_and_fetch_4 and __sync_sub_and_fetch_4 (3,668 call
 * sites). These replacements do the same operation with one ldrex/strex loop
 * between the same two barriers the kernel helper uses (dmb ish before and
 * after), so ordering guarantees are unchanged. */
#include "utils/logger.h"
#include <psp2/kernel/processmgr.h>
#include <pthread.h>
#include <so_util/so_util.h>
#include <stdint.h>
#include <string.h>
extern so_module so_mod;

#ifdef GANGSTAR_REFCOUNT_ATOMICS
/* Refcount ordering (GANGSTAR_REFCOUNT_ATOMICS). Static analysis of the 3,668
 * call sites (28 Nov 2026): they are inlined intrusive_ptr add_ref/release in
 * ~840 functions, plus id counters; locks use compare-and-swap. Reference
 * counting needs release order before an increment or decrement (earlier writes
 * stay before it) and acquire order only when a decrement reaches zero (before
 * the object is destroyed). So both keep the leading barrier; the trailing one
 * is dropped after an increment and after a decrement that leaves the count
 * non-zero. Atomicity (ldrex/strex) is unchanged. */
// Returns *p + v, stored atomically (release order).
__attribute__((naked, target("arm"))) int gangstar_sync_add_and_fetch_4(volatile int *p, int v) {
    __asm__ volatile(
        "dmb    ish\n"
        "1: ldrex r2, [r0]\n"
        "add    r2, r2, r1\n"
        "strex  r3, r2, [r0]\n"
        "cmp    r3, #0\n"
        "bne    1b\n"
        "mov    r0, r2\n"
        "bx     lr\n");
}

// Returns *p - v, stored atomically (release order; full barrier when it reaches zero).
__attribute__((naked, target("arm"))) int gangstar_sync_sub_and_fetch_4(volatile int *p, int v) {
    __asm__ volatile(
        "dmb    ish\n"
        "1: ldrex r2, [r0]\n"
        "sub    r2, r2, r1\n"
        "strex  r3, r2, [r0]\n"
        "cmp    r3, #0\n"
        "bne    1b\n"
        "mov    r0, r2\n"
        "cmp    r2, #0\n"
        "bxne   lr\n"
        "dmb    ish\n"
        "bx     lr\n");
}
#else
// Returns *p + v, stored atomically.
__attribute__((naked, target("arm"))) int gangstar_sync_add_and_fetch_4(volatile int *p, int v) {
    __asm__ volatile(
        "dmb    ish\n"
        "1: ldrex r2, [r0]\n"
        "add    r2, r2, r1\n"
        "strex  r3, r2, [r0]\n"
        "cmp    r3, #0\n"
        "bne    1b\n"
        "dmb    ish\n"
        "mov    r0, r2\n"
        "bx     lr\n");
}

// Returns *p - v, stored atomically.
__attribute__((naked, target("arm"))) int gangstar_sync_sub_and_fetch_4(volatile int *p, int v) {
    __asm__ volatile(
        "dmb    ish\n"
        "1: ldrex r2, [r0]\n"
        "sub    r2, r2, r1\n"
        "strex  r3, r2, [r0]\n"
        "cmp    r3, #0\n"
        "bne    1b\n"
        "dmb    ish\n"
        "mov    r0, r2\n"
        "bx     lr\n");
}
#endif

// Stores desired when *p == expected; returns the value seen. Like the engine's
// helper, a mismatch returns without a trailing barrier.
__attribute__((naked, target("arm"))) int gangstar_sync_val_compare_and_swap_4(volatile int *p, int expected, int desired) {
    __asm__ volatile(
        "dmb    ish\n"
        "1: ldrex r3, [r0]\n"
        "cmp    r3, r1\n"
        "bne    2f\n"
        "strex  ip, r2, [r0]\n"
        "cmp    ip, #0\n"
        "bne    1b\n"
        "dmb    ish\n"
        "mov    r0, r3\n"
        "bx     lr\n"
        "2: clrex\n"
        "mov    r0, r3\n"
        "bx     lr\n");
}

typedef int (*AddFetch)(volatile int *, int);
typedef int (*CompareSwap)(volatile int *, int, int);

static int semantics_ok(AddFetch add, AddFetch sub, CompareSwap cas) {
    volatile int v = 5;
    if (add(&v, 3) != 8 || v != 8) return 0;
    if (add(&v, -10) != -2 || v != -2) return 0;
    if (sub(&v, 1) != -3 || v != -3) return 0;
    if (sub(&v, -7) != 4 || v != 4) return 0;
    if (cas(&v, 4, 9) != 4 || v != 9) return 0;     // match: stores, returns old
    if (cas(&v, 4, 1) != 9 || v != 9) return 0;     // mismatch: unchanged, returns seen
    v = INT32_MAX;
    if (add(&v, 1) != INT32_MIN) return 0;          // wraps like the engine's add
    return 1;
}

#ifndef GANGSTAR_RELEASE_BUILD
static volatile int stress_counter;
static void *stress_worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 200000; ++i) { gangstar_sync_add_and_fetch_4(&stress_counter, 3); gangstar_sync_sub_and_fetch_4(&stress_counter, 1); }
    return NULL;
}
static void diagnostics(AddFetch engine_add) {
    pthread_t threads[3];
    stress_counter = 0;
    for (int i = 0; i < 3; ++i) pthread_create(&threads[i], NULL, stress_worker, NULL);
    for (int i = 0; i < 3; ++i) pthread_join(threads[i], NULL);
    volatile int counter = 0;
    uint64_t began = sceKernelGetProcessTimeWide();
    for (int i = 0; i < 200000; ++i) engine_add(&counter, 1);
    uint64_t engine_us = sceKernelGetProcessTimeWide() - began;
    began = sceKernelGetProcessTimeWide();
    for (int i = 0; i < 200000; ++i) gangstar_sync_add_and_fetch_4(&counter, 1);
    uint64_t direct_us = sceKernelGetProcessTimeWide() - began;
    l_info("RIO_ATOMIC_BENCH calls=200000 engine_us=%llu direct_us=%llu stress=%d expected=1200000 counter=%d",
        (unsigned long long)engine_us, (unsigned long long)direct_us, stress_counter, counter);
}
#endif

// The engine's helpers, exactly, up to and including their 0xffff0fc0 literal.
// (The port's kuser patch rewrites that literal to 0x9a000fc0 at load.)
static const uint32_t engine_add[] = {
    0xe92d41f0, 0xe59f7028, 0xe1a05000, 0xe1a06001, 0xe5950000, 0xe1a02005, 0xe0864000, 0xe1a01004,
    0xe12fff37, 0xe3500000, 0x1afffff8, 0xe1a00004, 0xe8bd81f0};
static const uint32_t engine_sub[] = {
    0xe92d41f0, 0xe59f7028, 0xe1a05000, 0xe1a06001, 0xe5950000, 0xe1a02005, 0xe0664000, 0xe1a01004,
    0xe12fff37, 0xe3500000, 0x1afffff8, 0xe1a00004, 0xe8bd81f0};
static const uint32_t engine_cas[] = {
    0xe92d41f0, 0xe59f8034, 0xe1a06000, 0xe1a05001, 0xe1a07002, 0xe5964000, 0xe1a00005, 0xe1550004,
    0xe1a01007, 0xe1a02006, 0x1a000002, 0xe12fff38, 0xe3500000, 0x1afffff6, 0xe1a00004, 0xe8bd81f0};

void gangstar_atomics_install(void) {
    // Unexported libgcc helpers: fixed offsets in the supported ELF.
    uintptr_t add = so_mod.text_base + 0x386bd8, sub = so_mod.text_base + 0x386c10, cas = so_mod.text_base + 0x387208;
    if (memcmp((void *)add, engine_add, sizeof(engine_add)) || memcmp((void *)sub, engine_sub, sizeof(engine_sub)) ||
        memcmp((void *)cas, engine_cas, sizeof(engine_cas))) {
        l_warn("Gangstar: atomic helpers not recognised; left on the kernel helper");
        return;
    }
    if (!semantics_ok((AddFetch)add, (AddFetch)sub, (CompareSwap)cas) ||
        !semantics_ok(gangstar_sync_add_and_fetch_4, gangstar_sync_sub_and_fetch_4, gangstar_sync_val_compare_and_swap_4)) {
        l_warn("Gangstar: atomic helper self-test failed; left on the kernel helper");
        return;
    }
#ifndef GANGSTAR_RELEASE_BUILD
    diagnostics((AddFetch)add);
#endif
    hook_addr(add, (uintptr_t)gangstar_sync_add_and_fetch_4);
    hook_addr(sub, (uintptr_t)gangstar_sync_sub_and_fetch_4);
    hook_addr(cas, (uintptr_t)gangstar_sync_val_compare_and_swap_4);
#ifdef GANGSTAR_REFCOUNT_ATOMICS
    l_info("Gangstar: atomic helpers use direct ldrex/strex (refcount ordering)");
#else
    l_info("Gangstar: atomic helpers use direct ldrex/strex");
#endif
}
