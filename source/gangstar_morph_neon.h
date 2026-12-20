#ifndef GANGSTAR_MORPH_NEON_H
#define GANGSTAR_MORPH_NEON_H
#include <stddef.h>
#include <stdint.h>
/* Morph-target blending works on float3 fields of strided vertices, one vertex
 * per iteration with each store right behind its own loads and multiply:
 *   setWeightedVertex<SIterator, const SIterator> (ELF 825ba8)  dst = w * src
 *                                                  (w == 1: dst = src)
 *   CMorphingMesh::morph (ELF 818258), two loops   dst = dst + src * w
 * While driving the output is 24 bytes per vertex and the source 32 bytes (one
 * cache line), about 1,800 to 2,800 vertices per call: ~6% of the frame thread
 * across the three (profile 19 Dec 2026). These do four vertices per step with
 * prefetch, in the engine's own operation order (non-fused multiply, then
 * add), so results are bit-identical. Weights are passed as raw float bits:
 * the engine is softfp and the port hardfp. */
void gangstar_morph_set(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count);
void gangstar_morph_copy(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride, unsigned count);
void gangstar_morph_add(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count);
/* setWeightedVertex itself. Each iterator is passed by value in two words:
 * the pointer, then a word whose low half is the stride. */
void gangstar_set_weighted_vertex(uint8_t *dst, uint32_t dst_stride_word, const uint8_t *src,
    uint32_t src_stride_word, uint32_t weight_bits, unsigned count);
// The engine's loops, one vertex at a time, for self-tests.
void gangstar_morph_set_reference(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count);
void gangstar_morph_add_reference(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
    uint32_t weight_bits, unsigned count);
#endif
