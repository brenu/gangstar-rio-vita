#include "gangstar_matrix.h"
#include <arm_neon.h>
#include <string.h>

GangstarMatrix4 *gangstar_matrix_mult34(const GangstarMatrix4 *a, const GangstarMatrix4 *b, GangstarMatrix4 *out) {
    // An identity operand copies the other one, flag included (65 bytes).
    if (a->identity) { memcpy(out, b, 65); return out; }
    if (b->identity) { memcpy(out, a, 65); return out; }
    // vld1q/vst1q need only 4-byte alignment; engine matrices are not 16-aligned.
    const float32x4_t a0 = vld1q_f32(&a->m[0]), a1 = vld1q_f32(&a->m[4]);
    const float32x4_t a2 = vld1q_f32(&a->m[8]), a3 = vld1q_f32(&a->m[12]);
    float32x4_t result[4];
    for (unsigned c = 0; c < 4; ++c) {
        const float32x4_t bc = vld1q_f32(&b->m[c * 4]);
        const float32x2_t xy = vget_low_f32(bc), zw = vget_high_f32(bc);
        float32x4_t column = c == 3 ? vmlaq_lane_f32(a3, a0, xy, 0) : vmulq_lane_f32(a0, xy, 0);
        column = vmlaq_lane_f32(column, a1, xy, 1);
        column = vmlaq_lane_f32(column, a2, zw, 0);
        // The source's w lane may hold anything (even NaN); the engine writes 0, or 1 for translation.
        result[c] = vsetq_lane_f32(c == 3 ? 1.0f : 0.0f, column, 3);
    }
    for (unsigned c = 0; c < 4; ++c) vst1q_f32(&out->m[c * 4], result[c]);
    out->identity = 0;
    return out;
}
