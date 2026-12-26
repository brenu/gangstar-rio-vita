/* Diagnostic (GANGSTAR_SKY_TIMING): release-build cost of the sky render and
 * of overrideVertexStreams (the batch vertex bake), logged per frame. */
#if defined(GANGSTAR_SKY_TIMING) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>
extern so_module so_mod;

static uintptr_t original_sky, original_override;
static uint64_t sky_us, override_us, override_sky_us;
static unsigned sky_calls, override_calls, in_sky;

static uintptr_t trampoline(const char *symbol, const uint32_t expected[2], uintptr_t hook) {
    uintptr_t address = so_symbol(&so_mod, symbol);
    if (!address || (address & 3) || memcmp((const void *)address, expected, 8)) {
        l_warn("RIO_SKY_TIMING: %s prologue not recognised", symbol);
        return 0;
    }
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, address, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size)
        return 0;
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    hook_addr(address, hook);
    return target;
}

static void h_sky(uint32_t self, uint32_t arg) {
    uint64_t t = sceKernelGetProcessTimeWide();
    ++in_sky;
    ((void (*)(uint32_t, uint32_t))original_sky)(self, arg);
    --in_sky;
    sky_us += sceKernelGetProcessTimeWide() - t; ++sky_calls;
}
typedef void (*OverrideFn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
static void h_override(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7,
    uint32_t a8, uint32_t a9, uint32_t a10) {
    uint64_t t = sceKernelGetProcessTimeWide();
    ((OverrideFn)original_override)(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);
    uint64_t d = sceKernelGetProcessTimeWide() - t;
    override_us += d; ++override_calls; if (in_sky) override_sky_us += d;
}

#define SUB_N 4
static uintptr_t sub_original[SUB_N];
static uint64_t sub_us[SUB_N]; static unsigned sub_calls[SUB_N], sub_depth[SUB_N];
static const char *const sub_names[SUB_N] = {"traverse", "mesh_render", "append_batch", "draw_pending"};
#define SUB_HOOK(i) static uint32_t h_sub##i(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { \
    if (!in_sky || sub_depth[i]) return ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))sub_original[i])(a, b, c, d); \
    uint64_t t = sceKernelGetProcessTimeWide(); ++sub_depth[i]; \
    uint32_t r = ((uint32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))sub_original[i])(a, b, c, d); \
    --sub_depth[i]; sub_us[i] += sceKernelGetProcessTimeWide() - t; ++sub_calls[i]; return r; }
SUB_HOOK(0) SUB_HOOK(1) SUB_HOOK(2) SUB_HOOK(3)

void gangstar_sky_timing_install(void) {
    static const uint32_t p_traverse[2] = {0xe92d4ff0, 0xe24dd01c}, p_render[2] = {0xe92d4ff0, 0xe590310c},
        p_append[2] = {0xe92d4ff0, 0xe590810c}, p_pending[2] = {0xe92d45f0, 0xe590510c};
    sub_original[0] = trampoline("_ZN6glitch5scene42SAnimateAndUpdateAbsolutePositionTraversal8traverseEPNS0_10ISceneNodeE", p_traverse, (uintptr_t)h_sub0);
    sub_original[1] = trampoline("_ZN6glitch7collada14CMeshSceneNode6renderEPv", p_render, (uintptr_t)h_sub1);
    sub_original[2] = trampoline("_ZN6glitch5video12IVideoDriver11appendBatchERKN5boost13intrusive_ptrIKNS0_14CVertexStreamsEEERKNS0_16CPrimitiveStreamEPPNS0_14CDriverBindingE", p_append, (uintptr_t)h_sub2);
    sub_original[3] = trampoline("_ZN6glitch5video12IVideoDriver16drawPendingBatchEv", p_pending, (uintptr_t)h_sub3);
    static const uint32_t sky_prologue[2] = {0xe92d4ff0, 0xed2d8b04};
    static const uint32_t override_prologue[2] = {0xe92d4ff0, 0xe24ddfbb};
    original_sky = trampoline("_ZN21CustomSkyBoxSceneNode6renderEPv", sky_prologue, (uintptr_t)h_sky);
    original_override = trampoline("_ZN6glitch4core21overrideVertexStreamsILb1ELb1EEEvPKhRKN5boost13intrusive_ptrIKNS_5video14"
        "CVertexStreamsEEEjjS3_RKNS5_IS7_EEPKNS6_9CMaterialEhPKNS6_12IVideoDriverEjj", override_prologue, (uintptr_t)h_override);
    l_info("RIO_SKY_TIMING installed sky=%d override=%d", original_sky != 0, original_override != 0);
}
void gangstar_sky_timing_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_SKY_TIMING sky_us_per_frame=%u sky_calls=%u bake_us_per_frame=%u bake_in_sky_us=%u bakes_per_frame=%u",
        (unsigned)(sky_us / frames), sky_calls / frames, (unsigned)(override_us / frames), (unsigned)(override_sky_us / frames),
        override_calls / frames);
    for (unsigned i = 0; i < SUB_N; ++i) {
        l_warn("RIO_SKY_TIMING part=%s us_per_frame=%u calls_per_frame=%u", sub_names[i], (unsigned)(sub_us[i] / frames), sub_calls[i] / frames);
        sub_us[i] = 0; sub_calls[i] = 0;
    }
    sky_us = override_us = override_sky_us = 0; sky_calls = override_calls = 0;
}
#endif
