/* Batching guard for GPU skinning (GANGSTAR_GPU_SKINNING).
 *
 * Once a character shader declares SkinWeights/SkinIndices (attributes 28/29),
 * unskinned meshes drawn with it are still merged into batches by
 * IVideoDriver::appendBatch. overrideVertexStreams copies every attribute in
 * shader mask & target mask & caller mask; batch targets accept all
 * attributes (mask 0xffffffff) but only have buffers for the ones the mesh
 * brought, so the skin slots are empty and the engine maps a null buffer
 * (IBuffer::map(this=NULL), seen on hardware 28 Nov 2026).
 *
 * The wrapper drops the skin attributes from the caller mask when the target
 * slot has no buffer: there is nothing to write. The batch is then drawn
 * without skin attributes; vitaGL feeds them as (0,0,0,1) and the patched
 * shader keeps the unskinned vertex (SkinWeights.x == 0). */
#include <stdint.h>

unsigned gangstar_gpu_skin_batch_dropped;   // calls whose mask lost a skin attribute

// target_map: attribute -> stream slot (0xff: none); target: CVertexStreams
// (stream slots of 16 bytes at +20, buffer pointer first).
uint32_t gangstar_gpu_skin_batch_mask(const uint8_t *target_map, uintptr_t target, uint32_t mask) {
    if (!target_map || !target) return mask;
    uint32_t original = mask;
    for (unsigned attribute = 28; attribute <= 29; ++attribute) {
        if (!(mask & (1u << attribute))) continue;
        unsigned slot = target_map[attribute];
        if (slot >= 32) continue;   // 0xff: the engine already skips it
        if (!*(const uint32_t *)(target + 20 + 16 * slot)) mask &= ~(1u << attribute);
    }
    if (mask != original) ++gangstar_gpu_skin_batch_dropped;
    return mask;
}

#if defined(GANGSTAR_GPU_SKINNING) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <string.h>
extern so_module so_mod;

typedef void (*OverrideFn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
    uint32_t);
static uintptr_t original_override;

// overrideVertexStreams<true,true>(src, src_streams&, a2, a3, target_map, target_streams&, material, technique,
// driver, a9, mask).
uint32_t gangstar_gpu_skin_batch_override_mask(uint32_t target_map, uint32_t target_ref, uint32_t mask) {
    return gangstar_gpu_skin_batch_mask((const uint8_t *)target_map, target_ref ? *(const uint32_t *)target_ref : 0, mask);
}
static void h_override(uint32_t src, uint32_t streams, uint32_t a2, uint32_t a3, uint32_t target_map, uint32_t target_ref,
    uint32_t material, uint32_t technique, uint32_t driver, uint32_t a9, uint32_t mask) {
    mask = gangstar_gpu_skin_batch_override_mask(target_map, target_ref, mask);
    ((OverrideFn)original_override)(src, streams, a2, a3, target_map, target_ref, material, technique, driver, a9, mask);
}

void gangstar_gpu_skin_batch_install(void) {
    static const char symbol[] = "_ZN6glitch4core21overrideVertexStreamsILb1ELb1EEEvPKhRKN5boost13intrusive_ptrIKNS_5video14"
        "CVertexStreamsEEEjjS3_RKNS5_IS7_EEPKNS6_9CMaterialEhPKNS6_12IVideoDriverEjj";
    uintptr_t address = so_symbol(&so_mod, symbol);
    static const uint32_t expected[2] = {0xe92d4ff0, 0xe24ddfbb};   // push {r4-fp,lr}; sub sp, sp, #748
    if (!address || (address & 3) || memcmp((const void *)address, expected, 8)) {
        l_warn("Gangstar GPU skinning: overrideVertexStreams prologue not recognised, batching guard off");
        return;
    }
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, address, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) {
        l_warn("Gangstar GPU skinning: no room for the batching guard");
        return;
    }
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    original_override = target;
    hook_addr(address, (uintptr_t)h_override);
    l_info("Gangstar GPU skinning: batching guard installed");
}
#endif
