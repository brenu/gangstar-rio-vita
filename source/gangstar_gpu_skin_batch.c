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

/* CPU fallback for skinned meshes whose source mesh morphs.
 *
 * CHardwareMatrixSkinTechnique::init copies the source mesh's vertex streams
 * once. A CMorphingMesh (type 1: near car bodies with damage targets, facial
 * animation) only has vertex streams while its per-frame process buffer is
 * held, so the GPU could draw nothing or stale data. This is a precaution, not
 * a proven fix: near car bodies still vanished with it on hardware (26 Dec
 * 2026), and stretched cutscene faces have not been retested.
 *
 * mesh: CSkinnedMesh (+60 source mesh, +96 hardware, +100 software technique);
 * buffer: SSkinBuffer (+12 chosen technique). Returns the technique to use. */
uint32_t gangstar_gpu_skin_technique(uint32_t source_type, uint32_t chosen, uint32_t hardware, uint32_t software) {
    return source_type == 1 && chosen == hardware && software ? software : chosen;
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
#ifdef GANGSTAR_RELEASE_PERF_LOG
static uintptr_t original_availability;
static uint16_t (*get_parameter_id)(uintptr_t, unsigned, unsigned, unsigned);
static struct { uintptr_t shader; unsigned bones; } observed[64];
static unsigned observed_count;
static uint32_t h_availability(uintptr_t technique, unsigned bones) {
    uint32_t result = ((uint32_t (*)(uintptr_t, unsigned))original_availability)(technique, bones);
    unsigned passes = *(const uint8_t *)(technique + 4);
    uintptr_t list = *(const uint32_t *)(technique + 8);
    if (!passes || passes > 16 || !list) return result;
    uintptr_t shader = *(const uint32_t *)(list + 32);
    if (!shader || !get_parameter_id) return result;
    for (unsigned i = 0; i < observed_count; ++i)
        if (observed[i].shader == shader && observed[i].bones == bones) return result;
    if (observed_count == 64) return result;
    observed[observed_count].shader = shader; observed[observed_count++].bones = bones;
    uint32_t attributes = 0;
    for (unsigned i = 0; i < passes; ++i) {
        uintptr_t s = *(const uint32_t *)(list + i * 52 + 32);
        if (s) attributes |= *(const uint32_t *)(s + 36);
    }
    unsigned id = get_parameter_id(shader, 13, 0, 0), capacity = 0;
    uintptr_t parameters = *(const uint32_t *)(shader + 20);
    if (id != 0xffff && parameters) capacity = *(const uint16_t *)(parameters + id * 16 + 8);
    l_warn("RIO_SKIN_AVAIL shader=0x%x program=%u bones=%u capacity=%u attributes=0x%x available=%u",
        (unsigned)shader, *(const uint32_t *)(shader + 56), bones, capacity, (unsigned)attributes, (unsigned)result);
    return result;
}
static void availability_install(void) {
    uintptr_t address = so_mod.text_base + 0x7bf848;
    const uint32_t expected[2] = {0xe92d4ff0, 0xe24dd00c};
    if (memcmp((void *)address, expected, sizeof(expected))) return;
    uint32_t literals[2] = {0}, code[6];
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, address, expected, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) return;
    get_parameter_id = (void *)(so_mod.text_base + 0x7705a0);
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    original_availability = target;
    hook_addr(address, (uintptr_t)h_availability);
}
#endif

static uintptr_t original_reverify;
// CSkinnedMesh::reverifySkinTechnique(SSkinBuffer const &) const: every user of
// a buffer's technique calls it first.
static void h_reverify(uintptr_t mesh, uintptr_t buffer) {
    ((void (*)(uintptr_t, uintptr_t))original_reverify)(mesh, buffer);
    uint32_t *chosen = (uint32_t *)(buffer + 12);
    uint32_t hardware = *(const uint32_t *)(mesh + 96);
    if (*chosen != hardware) return;
    uintptr_t source = *(const uint32_t *)(mesh + 60);
    if (!source) return;
    uint32_t type = ((uint32_t (*)(uintptr_t))*(const uint32_t *)(*(const uint32_t *)source + 0x30))(source);   // IMesh::getType
    uint32_t technique = gangstar_gpu_skin_technique(type, *chosen, hardware, *(const uint32_t *)(mesh + 100));
    if (technique == *chosen) return;
    *chosen = technique;
#ifdef GANGSTAR_RELEASE_PERF_LOG
    static unsigned kept;
    if (kept++ < 8) l_warn("RIO_SKIN_MORPH mesh=0x%x kept on CPU", (unsigned)mesh);
#endif
}
static int reverify_install(void) {
    uintptr_t address = so_symbol(&so_mod, "_ZNK6glitch7collada12CSkinnedMesh21reverifySkinTechniqueERKNS0_11SSkinBufferE");
    static const uint32_t expected[2] = {0xe92d41f0, 0xe1a05000};   // push {r4-r8,lr}; mov r5, r0
    if (!address || (address & 3) || memcmp((const void *)address, expected, 8)) return 0;
    uint32_t literals[2] = {0, 0}, code[6];
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, address, expected, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size)
        return 0;
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    original_reverify = target;
    hook_addr(address, (uintptr_t)h_reverify);
    return 1;
}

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
#ifdef GANGSTAR_RELEASE_PERF_LOG
    availability_install();
#endif
    // Without either guard GPU skinning corrupts meshes: leave shaders unpatched.
    extern int gangstar_gpu_skin_allowed;
    gangstar_gpu_skin_allowed = 0;
    if (!reverify_install()) {
        l_warn("Gangstar GPU skinning: morph guard not installed, skinning stays on the CPU");
        return;
    }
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
    gangstar_gpu_skin_allowed = 1;
    l_info("Gangstar GPU skinning: morph and batching guards installed");
}
#endif
