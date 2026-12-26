// Batching guard: skin attributes leave the copy mask only when the target
// slot has no buffer.
#include "../source/gangstar_gpu_skin_batch.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    uint32_t streams[5 + 32 * 4]; memset(streams, 0, sizeof(streams));
    uint8_t map[32]; for (unsigned i = 0; i < 32; ++i) map[i] = (uint8_t)i;
    uintptr_t target = (uintptr_t)streams;
    const uint32_t shader = 0x31120003u;
    streams[5 + 0 * 4] = 0x1000;    // Vertex has a buffer
    // Unskinned batch: no skin buffers -> both skin bits drop, nothing else changes.
    assert(gangstar_gpu_skin_batch_mask(map, target, shader) == 0x01120003u);
    assert(gangstar_gpu_skin_batch_dropped == 1);
    // Skinned target: buffers present -> mask kept.
    streams[5 + 28 * 4] = streams[5 + 29 * 4] = 0x2000;
    assert(gangstar_gpu_skin_batch_mask(map, target, shader) == shader);
    // Only one skin slot filled -> only the empty one drops.
    streams[5 + 29 * 4] = 0;
    assert(gangstar_gpu_skin_batch_mask(map, target, shader) == 0x11120003u);
    // Unmapped attribute (0xff) is left to the engine; empty other slots are untouched.
    map[28] = map[29] = 0xff;
    assert(gangstar_gpu_skin_batch_mask(map, target, shader) == shader);
    assert(gangstar_gpu_skin_batch_mask(map, target, 0x00000006u) == 0x00000006u);
    assert(gangstar_gpu_skin_batch_mask(NULL, target, shader) == shader && gangstar_gpu_skin_batch_mask(map, 0, shader) == shader);
    // Morphing source meshes (type 1) fall back to CPU skinning; plain ones keep the GPU.
    assert(gangstar_gpu_skin_technique(1, 0x100, 0x100, 0x200) == 0x200);
    assert(gangstar_gpu_skin_technique(0, 0x100, 0x100, 0x200) == 0x100);
    assert(gangstar_gpu_skin_technique(1, 0x200, 0x100, 0x200) == 0x200);
    assert(gangstar_gpu_skin_technique(1, 0x100, 0x100, 0) == 0x100);
    printf("GPU skin batching guard: skin attributes dropped only for empty target slots\n");
    return 0;
}
