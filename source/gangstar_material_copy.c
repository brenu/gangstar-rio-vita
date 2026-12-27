/* While batching, IVideoDriver::setMaterial keeps a copy of the current material and
 * makes a new one for about 120 materials a frame: destroy, free, allocate, construct.
 * Here the same copy is written over the old one. With the same renderer only the
 * references that differ are counted, and nothing is allocated. */
#if defined(GANGSTAR_MATERIAL_COPY) && defined(__vita__)
#include "gangstar_redirect.h"
#include "utils/logger.h"
#include <string.h>
static uintptr_t base;
static inline uint32_t mc_load(uint32_t at) { return *(const volatile uint32_t *)at; }
static inline unsigned mc_load16(uint32_t at) { return *(const volatile uint16_t *)at; }
static inline unsigned mc_load8(uint32_t at) { return *(const volatile uint8_t *)at; }
static inline void mc_store(uint32_t at, uint32_t v) { *(volatile uint32_t *)at = v; }
static inline void mc_store8(uint32_t at, uint32_t v) { *(volatile uint8_t *)at = (uint8_t)v; }
static inline void mc_copy(uint32_t to, uint32_t from, uint32_t bytes) { memcpy((void *)to, (const void *)from, bytes); }
static inline void mc_add_ref(uint32_t counter) { __atomic_fetch_add((int *)counter, 1, __ATOMIC_RELAXED); }
static inline void mc_drop(uint32_t release, uint32_t object) { ((void (*)(uint32_t *))(base + release))(&object); }
static inline void mc_drop_texture(uint32_t t) { mc_drop(0x3f4944, t); }
static inline void mc_drop_light(uint32_t l) { mc_drop(0x63fed8, l); }
static inline void mc_drop_name(uint32_t at) { ((void (*)(uint32_t))(base + 0x636f84))(at); }
static inline void mc_destroyed(uint32_t driver, uint32_t m) { ((void (*)(uint32_t, uint32_t))mc_load(mc_load(driver) + 508))(driver, m); }
static inline void mc_destruct(uint32_t m) { ((void (*)(uint32_t))(base + 0x74b36c))(m); }
static inline uint32_t mc_alloc(uint32_t bytes) { return ((uint32_t (*)(uint32_t))(base + 0x6680b0))(bytes); }
static inline void mc_free(uint32_t m) { ((void (*)(uint32_t))(base + 0x6680c8))(m); }
static inline void mc_init(uint32_t m, uint32_t values, uint32_t state) { ((void (*)(uint32_t, uint32_t, uint32_t, uint32_t))(base + 0x74b40c))(m, values, state, 0); }
static inline void mc_clean(uint32_t m, uint32_t pass) { ((void (*)(uint32_t, uint32_t))(base + 0x74a480))(m, pass); }
#include "gangstar_material_copy.h"

__attribute__((used)) uint32_t gangstar_material_copy(uint32_t driver, const uint32_t *material, uint32_t pass) {
#ifdef GANGSTAR_AB
    { extern int gangstar_ab_off; if (gangstar_ab_off) { mc_block = 0; return 0; } }
#endif
    if (mc_replace(driver, *material, pass & 255u)) return 1;
    mc_block = 0;                       // the engine frees it, and may get the same address back smaller
    return 0;
}
__attribute__((used)) static uint32_t copied, engine_way;
// In place of `ldr r0, [r4, #280]`: r4 the driver, r5 the material's pointer, r6 the pass.
__attribute__((naked, target("arm"))) static void copy_thunk(void) {
    __asm__ volatile(
        "mov r0, r4\n" "mov r1, r5\n" "mov r2, r6\n"
        "bl gangstar_material_copy\n"
        "cmp r0, #0\n" "ldr r0, [r4, #280]\n"
        "movwne ip, #:lower16:copied\n" "movtne ip, #:upper16:copied\n"
        "movweq ip, #:lower16:engine_way\n" "movteq ip, #:upper16:engine_way\n" "ldr pc, [ip]\n");
}
void gangstar_material_copy_install(void) {
    base = so_mod.text_base; copied = base + 0x778010u; engine_way = base + 0x7780c8u;
    if (mc_load(copied) != 0xe5948110u || mc_load(engine_way) != 0xe3500000u || !gangstar_redirect(0x7780c4u, 0xe5940118u, copy_thunk, 0))
        l_warn("RIO_MATERIAL_COPY engine code not recognised");
}
void gangstar_material_copy_report(unsigned frames) {
    if (!frames) return;
    l_warn("RIO_MATERIAL_COPY per_frame_x10 same_renderer=%u other_renderer=%u allocated=%u", mc_same * 10 / frames, mc_other * 10 / frames, mc_new * 10 / frames);
    mc_same = mc_other = mc_new = 0;
}
#endif
