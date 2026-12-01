#include "gangstar_vertex_xform.h"
#include <arm_neon.h>
#include <string.h>

static inline float load_float(const uint8_t *p) { float v; memcpy(&v, p, sizeof(v)); return v; }
static inline void store_float(uint8_t *p, float v) { memcpy(p, &v, sizeof(v)); }

float gangstar_vertex_xform(const uint8_t *src, size_t src_stride, uint8_t *dst, size_t dst_stride,
    unsigned count, const float *matrix) {
    float last_z = 0.0f;
    const float32x4_t c0 = vld1q_f32(matrix), c1 = vld1q_f32(matrix + 4);
    const float32x4_t c2 = vld1q_f32(matrix + 8), c3 = vld1q_f32(matrix + 12);
    for (unsigned i = 0; i < count; ++i, src += src_stride, dst += dst_stride) {
        // Load before storing: the engine may transform a buffer in place.
        const float x = load_float(src), y = load_float(src + 4), z = load_float(src + 8);
        last_z = z;
        float32x4_t out = vmulq_n_f32(c1, y);
        out = vmlaq_n_f32(out, c0, x);
        out = vaddq_f32(out, c3);
        out = vmlaq_n_f32(out, c2, z);
        store_float(dst, vgetq_lane_f32(out, 0));
        store_float(dst + 4, vgetq_lane_f32(out, 1));
        store_float(dst + 8, vgetq_lane_f32(out, 2));
    }
    return last_z;
}

void gangstar_vertex_xform_reference(const uint8_t *src, size_t src_stride, uint8_t *dst, size_t dst_stride,
    unsigned count, const float *m) {
    for (unsigned i = 0; i < count; ++i, src += src_stride, dst += dst_stride) {
        const float x = load_float(src), y = load_float(src + 4), z = load_float(src + 8);
        float out[3];
        for (unsigned r = 0; r < 3; ++r) {
            volatile float t = m[4 + r] * y;   // volatile keeps the engine's evaluation order
            t = t + m[r] * x;
            t = t + m[12 + r];
            t = t + m[8 + r] * z;
            out[r] = t;
        }
        store_float(dst, out[0]); store_float(dst + 4, out[1]); store_float(dst + 8, out[2]);
    }
}

#ifdef __vita__
#include "utils/logger.h"
#include <so_util/so_util.h>
extern so_module so_mod;
uintptr_t gangstar_vertex_xform_resume;

/* Replaces ELF 7ab9f8 (the loop's preamble). Entry state, as the engine left it:
 * r0 = 0, r1 = source stride, r2 = destination stride, r3 = source, r5 = count
 * (16-bit after -1), r6 = destination, sp = the function's frame with the matrix
 * at sp+640. Exit state matches the original loop: r0 = ip = vertices,
 * r3/r6 advanced, s12/s13 = matrix entries at sp+648/sp+680, s14 = last source z (before an in-place store),
 * s15 = last result z, flags from cmp r0, ip. Then continue at ELF 7ab2dc. */
__attribute__((naked, target("arm"))) void gangstar_vertex_xform_thunk(void) {
    __asm__ volatile(
        "push   {r1, r2, r3, lr}\n"
        "vpush  {d0-d7}\n"
        "vpush  {d16-d31}\n"
        "sub    ip, r5, #1\n"
        "uxth   ip, ip\n"
        "add    ip, ip, #1\n"
        "add    lr, sp, #848\n"            /* 208 bytes pushed + 640 */
        "sub    sp, sp, #8\n"
        "str    ip, [sp]\n"                /* count */
        "str    lr, [sp, #4]\n"            /* matrix */
        "mov    r0, r3\n"                  /* src */
        "mov    r3, r2\n"                  /* dst stride (r1 = src stride already) */
        "mov    r2, r6\n"                  /* dst */
        "bl     gangstar_vertex_xform\n"   /* r0 = last source z (softfp) */
        "add    sp, sp, #8\n"
        "vpop   {d16-d31}\n"
        "vpop   {d0-d7}\n"
        "pop    {r1, r2, r3, lr}\n"
        "sub    ip, r5, #1\n"
        "uxth   ip, ip\n"
        "add    ip, ip, #1\n"
        "mla    r3, ip, r1, r3\n"
        "mla    r6, ip, r2, r6\n"
        "vmov   s14, r0\n"
        "sub    r0, r6, r2\n"
        "vldr   s15, [r0, #8]\n"
        "vldr   s12, [sp, #648]\n"
        "vldr   s13, [sp, #680]\n"
        "mov    r0, ip\n"
        "cmp    r0, ip\n"
        "push   {r0, r1}\n"
        "ldr    r0, =gangstar_vertex_xform_resume\n"
        "ldr    r0, [r0]\n"
        "str    r0, [sp, #4]\n"
        "pop    {r0, pc}\n"
        ".ltorg\n");
}

// Engine bytes from the loop preamble through the branch out (ELF 7ab9f8-7abaa8).
static const uint32_t expected_loop[] = {
    0xe245c001, 0xe6ffc07c, 0xe28cc001, 0xedd37a01, 0xed9d6aa4, 0xee667a27, 0xedd36a00, 0xed9d6aa0,
    0xed937a02, 0xe2800001, 0xe150000c, 0xee467a26, 0xeddd6aac, 0xee777aa6, 0xeddd6aa8, 0xee467a87,
    0xedc67a00, 0xedd37a01, 0xed9d6aa5, 0xee667a27, 0xedd36a00, 0xed9d6aa1, 0xed937a02, 0xee467a26,
    0xeddd6aad, 0xee777aa6, 0xeddd6aa9, 0xee467a87, 0xedc67a01, 0xedd37a01, 0xed9d6aa6, 0xee667a27,
    0xedd36a00, 0xed9d6aa2, 0xed937a02, 0xe0833001, 0xee467a26, 0xeddd6aae, 0xee777aa6, 0xeddd6aaa,
    0xee467a87, 0xedc67a02, 0xe0866002, 0x1affffd6, 0xeafffe0b};

static int self_test(void) {
    static float matrix[16];
    static uint8_t src[64 * 20], fast[64 * 16], slow[64 * 16];
    for (unsigned i = 0; i < 16; ++i) matrix[i] = 0.75f * (float)i - 3.1f;
    for (unsigned i = 0; i < sizeof(src) / 4; ++i) { float v = (float)(int)(i * 37u % 199u) * 0.37f - 30.0f; memcpy(src + i * 4, &v, 4); }
    gangstar_vertex_xform(src, 20, fast, 16, 64, matrix);
    gangstar_vertex_xform_reference(src, 20, slow, 16, 64, matrix);
    for (unsigned v = 0; v < 64; ++v) if (memcmp(fast + v * 16, slow + v * 16, 12)) return 0;
    return 1;
}

void gangstar_vertex_xform_install(void) {
    uintptr_t function = so_symbol(&so_mod,
        "_ZN6glitch4core21overrideVertexStreamsILb1ELb1EEEvPKhRKN5boost13intrusive_ptrIKNS_5video14CVertexStreamsEEEjjS3_RKNS5_IS7_EEPKNS6_9CMaterialEhPKNS6_12IVideoDriverEjj");
    uintptr_t loop = function + 0x948, resume = function + 0x22c;
    if (!function || memcmp((void *)loop, expected_loop, sizeof(expected_loop))) {
        l_warn("Gangstar: vertex transform loop not recognised; left scalar");
        return;
    }
    if (!self_test()) { l_warn("Gangstar: vertex transform self-test failed; left scalar"); return; }
    gangstar_vertex_xform_resume = resume;
    hook_addr(loop, (uintptr_t)gangstar_vertex_xform_thunk);
    l_info("Gangstar: vertex transform loop vectorised");
}
#endif
