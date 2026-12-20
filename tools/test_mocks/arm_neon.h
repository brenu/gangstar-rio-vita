/* Host stand-in for the few NEON intrinsics the port uses, so host tests run
 * the same source. Lane-wise semantics match NEON (non-fused multiply-add). */
#ifndef GANGSTAR_TEST_ARM_NEON_H
#define GANGSTAR_TEST_ARM_NEON_H
#include <string.h>
typedef float float32x4_t __attribute__((vector_size(16)));
static inline float32x4_t vld1q_f32(const float *p) { float32x4_t v; memcpy(&v, p, sizeof(v)); return v; }
static inline void vst1q_f32(float *p, float32x4_t v) { memcpy(p, &v, sizeof(v)); }
static inline float32x4_t vmulq_n_f32(float32x4_t a, float s) { return a * s; }
static inline float32x4_t vmlaq_n_f32(float32x4_t acc, float32x4_t a, float s) {
    float32x4_t product = a * s;
    return acc + product;
}
static inline float32x4_t vaddq_f32(float32x4_t a, float32x4_t b) { return a + b; }
#define vgetq_lane_f32(vector, lane) ((vector)[(lane)])
typedef float float32x2_t __attribute__((vector_size(8)));
static inline float32x2_t vget_low_f32(float32x4_t v) { return (float32x2_t){v[0], v[1]}; }
static inline float32x2_t vget_high_f32(float32x4_t v) { return (float32x2_t){v[2], v[3]}; }
#define vmulq_lane_f32(a, v, lane) vmulq_n_f32((a), (v)[(lane)])
#define vmlaq_lane_f32(acc, a, v, lane) vmlaq_n_f32((acc), (a), (v)[(lane)])
static inline float32x2_t vld1_f32(const float *p) { float32x2_t v; memcpy(&v, p, sizeof(v)); return v; }
static inline float32x2_t vld1_dup_f32(const float *p) { float s; memcpy(&s, p, sizeof(s)); return (float32x2_t){s, s}; }
static inline float32x4_t vcombine_f32(float32x2_t low, float32x2_t high) { return (float32x4_t){low[0], low[1], high[0], high[1]}; }
static inline void vst1_f32(float *p, float32x2_t v) { memcpy(p, &v, sizeof(v)); }
#define vst1q_lane_f32(p, vector, lane) ({ float _s = (vector)[(lane)]; memcpy((p), &_s, sizeof(_s)); })
#define vsetq_lane_f32(value, vector, lane) ({ float32x4_t _v = (vector); _v[(lane)] = (value); _v; })
#endif
