#include "gangstar_morph_neon.h"
#include <arm_neon.h>
#include <string.h>

static inline float load_float(const uint8_t *p) { float v; memcpy(&v, p, sizeof(v)); return v; }
static inline void store_float(uint8_t *p, float v) { memcpy(p, &v, sizeof(v)); }
static inline float bits_float(uint32_t bits) { float v; memcpy(&v, &bits, sizeof(v)); return v; }
// Only x, y, z are read and written: the rest of each vertex belongs to other
// fields. Lane loads and stores keep the data in NEON registers (no round trip
// through core registers); vld1/vst1 without an alignment hint accept any address.
static inline float32x4_t load3(const uint8_t *p) {
    return vcombine_f32(vld1_f32((const float *)p), vld1_dup_f32((const float *)(p + 8)));
}
static inline void store3(uint8_t *p, float32x4_t v) {
    vst1_f32((float *)p, vget_low_f32(v));
    vst1q_lane_f32((float *)(p + 8), v, 2);
}
// The source is one cache line per vertex: fetch eight vertices ahead.
#define MORPH_AHEAD 8u

void gangstar_morph_set(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count) {
    const float w = bits_float(weight_bits);
    unsigned i = 0;
    for (; i + 4 <= count; i += 4) {
        __builtin_prefetch(src + MORPH_AHEAD * src_stride);
        __builtin_prefetch(src + (MORPH_AHEAD + 2) * src_stride);
        __builtin_prefetch(dst + MORPH_AHEAD * dst_stride, 1);
        // Load all four before storing: the engine may blend a buffer in place.
        float32x4_t a = load3(src), b = load3(src + src_stride);
        float32x4_t c = load3(src + 2 * src_stride), d = load3(src + 3 * src_stride);
        store3(dst, vmulq_n_f32(a, w));
        store3(dst + dst_stride, vmulq_n_f32(b, w));
        store3(dst + 2 * dst_stride, vmulq_n_f32(c, w));
        store3(dst + 3 * dst_stride, vmulq_n_f32(d, w));
        src += 4 * src_stride; dst += 4 * dst_stride;
    }
    for (; i < count; ++i, src += src_stride, dst += dst_stride) store3(dst, vmulq_n_f32(load3(src), w));
}

void gangstar_morph_copy(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride, unsigned count) {
    unsigned i = 0;
    for (; i + 4 <= count; i += 4) {
        __builtin_prefetch(src + MORPH_AHEAD * src_stride);
        __builtin_prefetch(src + (MORPH_AHEAD + 2) * src_stride);
        __builtin_prefetch(dst + MORPH_AHEAD * dst_stride, 1);
        uint32_t a[3], b[3], c[3], d[3];
        memcpy(a, src, 12); memcpy(b, src + src_stride, 12);
        memcpy(c, src + 2 * src_stride, 12); memcpy(d, src + 3 * src_stride, 12);
        memcpy(dst, a, 12); memcpy(dst + dst_stride, b, 12);
        memcpy(dst + 2 * dst_stride, c, 12); memcpy(dst + 3 * dst_stride, d, 12);
        src += 4 * src_stride; dst += 4 * dst_stride;
    }
    for (; i < count; ++i, src += src_stride, dst += dst_stride) { uint32_t a[3]; memcpy(a, src, 12); memcpy(dst, a, 12); }
}

void gangstar_morph_add(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count) {
    const float w = bits_float(weight_bits);
    unsigned i = 0;
    for (; i + 4 <= count; i += 4) {
        __builtin_prefetch(src + MORPH_AHEAD * src_stride);
        __builtin_prefetch(src + (MORPH_AHEAD + 2) * src_stride);
        __builtin_prefetch(dst + MORPH_AHEAD * dst_stride, 1);
        float32x4_t a = load3(src), b = load3(src + src_stride);
        float32x4_t c = load3(src + 2 * src_stride), d = load3(src + 3 * src_stride);
        float32x4_t p = load3(dst), q = load3(dst + dst_stride);
        float32x4_t r = load3(dst + 2 * dst_stride), s = load3(dst + 3 * dst_stride);
        store3(dst, vmlaq_n_f32(p, a, w));
        store3(dst + dst_stride, vmlaq_n_f32(q, b, w));
        store3(dst + 2 * dst_stride, vmlaq_n_f32(r, c, w));
        store3(dst + 3 * dst_stride, vmlaq_n_f32(s, d, w));
        src += 4 * src_stride; dst += 4 * dst_stride;
    }
    for (; i < count; ++i, src += src_stride, dst += dst_stride)
        store3(dst, vmlaq_n_f32(load3(dst), load3(src), w));
}

void gangstar_set_weighted_vertex(uint8_t *dst, uint32_t dst_stride_word, const uint8_t *src,
    uint32_t src_stride_word, uint32_t weight_bits, unsigned count) {
    // The engine's branches: zero weight writes nothing; weight one copies,
    // with one memcpy when both sides are packed float3.
    const size_t dst_stride = dst_stride_word & 0xffffu, src_stride = src_stride_word & 0xffffu;
    const float w = bits_float(weight_bits);
    if (w == 0.0f) return;
    if (w == 1.0f) {
        if (dst_stride == 12 && src_stride == 12) memcpy(dst, src, (size_t)(count * 12u));
        else gangstar_morph_copy(dst, dst_stride, src, src_stride, count);
        return;
    }
    gangstar_morph_set(dst, dst_stride, src, src_stride, weight_bits, count);
}

void gangstar_morph_set_reference(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count) {
    const float w = bits_float(weight_bits);
    for (unsigned i = 0; i < count; ++i, src += src_stride, dst += dst_stride) {
        const float x = load_float(src), y = load_float(src + 4), z = load_float(src + 8);
        store_float(dst, w * x); store_float(dst + 4, w * y); store_float(dst + 8, w * z);
    }
}

void gangstar_morph_add_reference(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count) {
    const float w = bits_float(weight_bits);
    for (unsigned i = 0; i < count; ++i, src += src_stride, dst += dst_stride)
        for (unsigned k = 0; k < 3; ++k) {
            volatile float product = load_float(src + 4 * k) * w;   // vmla: rounded product, then add
            store_float(dst + 4 * k, load_float(dst + 4 * k) + product);
        }
}

#ifdef __vita__
#include "utils/logger.h"
#include <so_util/so_util.h>
extern so_module so_mod;
uintptr_t gangstar_morph_resume_a, gangstar_morph_resume_b;

#ifndef GANGSTAR_RELEASE_BUILD
/* Calls, vertices and time per path, so a run shows the cost per vertex
 * whatever the amount of morphing on screen. */
#include <psp2/kernel/processmgr.h>
enum {MORPH_SKIP, MORPH_PACKED, MORPH_COPY, MORPH_SET, MORPH_ADD, MORPH_PATHS};
static struct {unsigned calls; uint64_t vertices, us;} morph_stats[MORPH_PATHS];
static inline uint64_t morph_clock(void) { return sceKernelGetProcessTimeWide(); }
static inline void morph_note(unsigned path, unsigned count, uint64_t began) {
    morph_stats[path].calls++; morph_stats[path].vertices += count; morph_stats[path].us += morph_clock() - began;
}
void gangstar_morph_neon_report(void) {
    static const char *names[MORPH_PATHS] = {"skip", "packed_copy", "copy", "set", "add"};
    typeof(morph_stats) s; memcpy(s, morph_stats, sizeof(s)); memset(morph_stats, 0, sizeof(morph_stats));
    for (unsigned i = 0; i < MORPH_PATHS; ++i)
        l_info("RIO_MORPH path=%s calls=%u vertices=%llu us=%llu", names[i], s[i].calls,
            (unsigned long long)s[i].vertices, (unsigned long long)s[i].us);
}
#else
static inline uint64_t morph_clock(void) { return 0; }
static inline void morph_note(unsigned path, unsigned count, uint64_t began) { (void)path; (void)count; (void)began; }
enum {MORPH_SKIP, MORPH_PACKED, MORPH_COPY, MORPH_SET, MORPH_ADD};
#endif
static void set_weighted_entry(uint8_t *dst, uint32_t dst_stride_word, const uint8_t *src,
    uint32_t src_stride_word, uint32_t weight_bits, unsigned count) {
    const uint64_t began = morph_clock();
    gangstar_set_weighted_vertex(dst, dst_stride_word, src, src_stride_word, weight_bits, count);
    const float w = bits_float(weight_bits);
    const unsigned path = w == 0.0f ? MORPH_SKIP : w != 1.0f ? MORPH_SET :
        ((dst_stride_word & 0xffffu) == 12 && (src_stride_word & 0xffffu) == 12) ? MORPH_PACKED : MORPH_COPY;
    morph_note(path, count, began);
}
// The thunks' call: blend, counted in diagnostic builds.
void gangstar_morph_add_entry(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count) {
    const uint64_t began = morph_clock();
    gangstar_morph_add(dst, dst_stride, src, src_stride, weight_bits, count);
    morph_note(MORPH_ADD, count, began);
}

/* Replaces ELF 8188a0, the second blend loop in morph. Entry state:
 * r2 = destination, ip = destination stride, [sp+12] = source, r3 = source
 * stride, sl = vertices (non-zero), s15 = weight. Exit state as the loop
 * leaves it: r0 = sl, r1/r2 advanced by sl vertices. The code after it
 * (ELF 8188ec) reloads every other register it reads. */
__attribute__((naked, target("arm"))) void gangstar_morph_thunk_a(void) {
    __asm__ volatile(
        "push   {r0, r1, r2, r3, ip, lr}\n"   /* 24 bytes */
        "vpush  {d0-d7}\n"                    /* 64 */
        "vpush  {d16-d31}\n"                  /* 128: 216 in all */
        "sub    sp, sp, #8\n"
        "str    sl, [sp, #4]\n"               /* count */
        "vmov   lr, s15\n"
        "str    lr, [sp]\n"                   /* weight bits */
        "ldr    lr, [sp, #236]\n"             /* 8 + 216 + 12: source */
        "mov    r0, r2\n"                     /* destination */
        "mov    r1, ip\n"                     /* destination stride */
        "mov    r2, lr\n"                     /* source; r3 = source stride already */
        "bl     gangstar_morph_add_entry\n"
        "add    sp, sp, #8\n"
        "vpop   {d16-d31}\n"
        "vpop   {d0-d7}\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    r1, [sp, #12]\n"
        "mla    r1, sl, r3, r1\n"
        "mla    r2, sl, ip, r2\n"
        "mov    r0, sl\n"
        "push   {r0, r1}\n"
        "ldr    r0, =gangstar_morph_resume_a\n"
        "ldr    r0, [r0]\n"
        "str    r0, [sp, #4]\n"
        "pop    {r0, pc}\n"
        ".ltorg\n");
}

/* Replaces ELF 818978, the first blend loop in morph. Entry state:
 * [sp+48] = destination, r9 = destination stride, r2 = source, r1 = source
 * stride, sl = vertices (non-zero), s12 = weight. Exit state as the loop
 * leaves it: r0 = sl, r2/r3 advanced by sl vertices; then ELF 818808, which
 * reloads every other register it reads. */
__attribute__((naked, target("arm"))) void gangstar_morph_thunk_b(void) {
    __asm__ volatile(
        "push   {r0, r1, r2, r3, ip, lr}\n"
        "vpush  {d0-d7}\n"
        "vpush  {d16-d31}\n"
        "sub    sp, sp, #8\n"
        "str    sl, [sp, #4]\n"
        "vmov   lr, s12\n"
        "str    lr, [sp]\n"
        "ldr    r0, [sp, #272]\n"             /* 8 + 216 + 48: destination */
        "mov    r3, r1\n"                     /* source stride */
        "mov    r1, r9\n"                     /* destination stride; r2 = source already */
        "bl     gangstar_morph_add_entry\n"
        "add    sp, sp, #8\n"
        "vpop   {d16-d31}\n"
        "vpop   {d0-d7}\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    r3, [sp, #48]\n"
        "mla    r3, sl, r9, r3\n"
        "mla    r2, sl, r1, r2\n"
        "mov    r0, sl\n"
        "push   {r0, r1}\n"
        "ldr    r0, =gangstar_morph_resume_b\n"
        "ldr    r0, [r0]\n"
        "str    r0, [sp, #4]\n"
        "pop    {r0, pc}\n"
        ".ltorg\n");
}

// Engine bytes of setWeightedVertex (ELF 825ba8-825ca0).
static const uint32_t expected_set[] = {
    0xe92d0030, 0xe24dd010, 0xeddd7a06, 0xeef57a40, 0xe1a0400d, 0xe28d5008, 0xe59dc01c, 0xe884000c,
    0xe8850003, 0xeef1fa10, 0xe1dd20bc, 0xe59d1000, 0xe1dd40b4, 0x0a000014, 0xeeb77a00, 0xeef47a47,
    0xeef1fa10, 0x0a000013, 0xe35c0000, 0x0a00000e, 0xe3a03000, 0xed917a00, 0xedd16a01, 0xee276a87,
    0xed917a02, 0xe2833001, 0xe0811004, 0xe153000c, 0xee676aa6, 0xed806a00, 0xee277a87, 0xedc06a01,
    0xed807a02, 0xe0800002, 0x1afffff1, 0xe28dd010, 0xe8bd0030, 0xe12fff1e, 0xe352000c, 0x0a00000e,
    0xe35c0000, 0x0afffff8, 0xe3a03000, 0xe2833001, 0xedd17a00, 0xe153000c, 0xedc07a00, 0xedd17a01,
    0xedc07a01, 0xedd17a02, 0xe0811004, 0xedc07a02, 0xe0800002, 0x1afffff4, 0xeaffffeb, 0xe354000c,
    0x1affffee, 0xe08cc08c, 0xe1a0210c, 0xe28dd010, 0xe8bd0030, 0xeaed2ca9};
// Engine bytes of morph's loops, entry through the backward branch (ELF 8188a0-8188ec, 818978-8189c8).
static const uint32_t expected_a[] = {
    0xe59d100c, 0xe3a00000, 0xed917a00, 0xed915a01, 0xedd15a02, 0xed926a00, 0xedd26a01, 0xee076a27,
    0xed927a02, 0xe2800001, 0xe150000a, 0xe0811003, 0xee456a27, 0xed826a00, 0xee057aa7, 0xedc26a01,
    0xed827a02, 0xe082200c, 0x1affffee};
static const uint32_t expected_b[] = {
    0xe59d3030, 0xe3a00000, 0xedd27a00, 0xed925a01, 0xedd25a02, 0xedd36a00, 0xed937a01, 0xee476a86,
    0xedd37a02, 0xe2800001, 0xe150000a, 0xe0822001, 0xee057a06, 0xedc36a00, 0xee457a86, 0xed837a01,
    0xedc37a02, 0xe0833009, 0x1affffee, 0xeaffff8f};

static int self_test(void) {
    static uint8_t src[37 * 32], fast[37 * 24], slow[37 * 24];
    for (unsigned i = 0; i < sizeof(src) / 4; ++i) { float v = (float)(int)(i * 37u % 199u) * 0.37f - 30.0f; memcpy(src + i * 4, &v, 4); }
    for (unsigned i = 0; i < sizeof(fast) / 4; ++i) { float v = (float)(int)(i * 53u % 211u) * 0.21f - 20.0f; memcpy(fast + i * 4, &v, 4); }
    float weight = 0.3125f - 0.0007f; uint32_t bits; memcpy(&bits, &weight, 4);
    memcpy(slow, fast, sizeof(fast));
    gangstar_morph_add(fast, 24, src, 32, bits, 37);
    gangstar_morph_add_reference(slow, 24, src, 32, bits, 37);
    if (memcmp(fast, slow, sizeof(fast))) return 0;
    gangstar_morph_set(fast, 24, src, 32, bits, 37);
    gangstar_morph_set_reference(slow, 24, src, 32, bits, 37);
    return !memcmp(fast, slow, sizeof(fast));
}

void gangstar_morph_neon_install(void) {
    uintptr_t set = so_symbol(&so_mod,
        "_ZN6glitch7collada17setWeightedVertexINS_5video13SVertexStream13SAccessorBaseINS_4core8vector3dIfEEE9SIteratorENS4_IKS7_E9SIteratorEEEvT_T0_fj");
    uintptr_t morph = so_symbol(&so_mod, "_ZN6glitch7collada13CMorphingMesh5morphEj");
    if (!self_test()) { l_warn("Gangstar: morph blend self-test failed; left scalar"); return; }
    if (set && !memcmp((void *)set, expected_set, sizeof(expected_set))) {
        hook_addr(set, (uintptr_t)set_weighted_entry);
        l_info("Gangstar: setWeightedVertex vectorised");
    } else l_warn("Gangstar: setWeightedVertex not recognised; left scalar");
    if (morph && !memcmp((void *)(morph + 0x648), expected_a, sizeof(expected_a)) &&
        !memcmp((void *)(morph + 0x720), expected_b, sizeof(expected_b))) {
        gangstar_morph_resume_a = morph + 0x694;
        gangstar_morph_resume_b = morph + 0x5b0;
        hook_addr(morph + 0x648, (uintptr_t)gangstar_morph_thunk_a);
        hook_addr(morph + 0x720, (uintptr_t)gangstar_morph_thunk_b);
        l_info("Gangstar: morph blend loops vectorised");
    } else l_warn("Gangstar: morph blend loops not recognised; left scalar");
}
#endif
