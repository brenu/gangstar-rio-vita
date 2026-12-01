#ifndef GANGSTAR_VERTEX_XFORM_H
#define GANGSTAR_VERTEX_XFORM_H
#include <stddef.h>
#include <stdint.h>
/* overrideVertexStreams<true,true> (ELF 7ab0b0) transforms float3 positions
 * by an affine matrix in a scalar loop (ELF 7ab9f8-7abaa8) that reloads all
 * twelve matrix values from the stack for every vertex: ~1.6% of the frame
 * thread while driving (profile 27 Nov 2026). The matrix is four columns of
 * four floats; each output lane is ((c1*y + c0*x) + c3) + c2*z, the engine's
 * own operation order, so results are bit-identical. */
// Returns the last vertex's source z (read before any in-place store), as the
// engine's loop leaves it in s14; 0 when count is 0.
float gangstar_vertex_xform(const uint8_t *src, size_t src_stride, uint8_t *dst, size_t dst_stride,
    unsigned count, const float *matrix);
// The engine's loop, one vertex at a time, for self-tests.
void gangstar_vertex_xform_reference(const uint8_t *src, size_t src_stride, uint8_t *dst, size_t dst_stride,
    unsigned count, const float *matrix);
#endif
