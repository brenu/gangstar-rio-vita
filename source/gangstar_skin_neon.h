#ifndef GANGSTAR_SKIN_NEON_H
#define GANGSTAR_SKIN_NEON_H
#include <stddef.h>
#include <stdint.h>

/* One run of CSoftwareSkinTechnique::skin's per-vertex loop.
 * Per vertex record: 4 bone-index bytes, then float weights; rec points at the
 * weights. Stream 0 is the position (affine), streams 1..3 are directions.
 * Bone matrices are 17 floats apart, column-major (translation at 12..14). */
typedef struct {
    unsigned verts;
    const uint8_t *rec;
    size_t rec_stride;
    const uint8_t *owner;        // count = byte at (*(owner + 4)) + 112, read per vertex
    uintptr_t matrix_slot;       // matrices = *(float **)*(uintptr_t *)matrix_slot, read per vertex
    unsigned streams;            // 1, 2 or 4
    const uint8_t *src[4];
    size_t src_stride[4];
    uint8_t *dst[4];
    size_t dst_stride[4];
} RioSkinJob;

void gangstar_skin_run(const RioSkinJob *job);
void gangstar_skin_slice(const RioSkinJob *job, unsigned first, unsigned count);
int gangstar_skin_splittable(const RioSkinJob *job);
// Same results with the engine's own scalar operation order (for checks).
void gangstar_skin_reference(const RioSkinJob *job);
int gangstar_skin_self_test(void);
#endif
