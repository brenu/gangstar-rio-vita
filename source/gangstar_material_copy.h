// See gangstar_material_copy.c. The includer provides the memory access and the engine's own calls (mc_*).
#define MC_REFS 64u
#define MC_ROOM 1024u
static uint32_t mc_block, mc_room;      // the copy's memory, when it was allocated here
static unsigned mc_same, mc_other, mc_new;
static inline uint32_t mc_def(uint32_t renderer, unsigned i) { return mc_load(renderer + 32) + i * 16; }

// Same renderer: the copy already has the right shape. 0 (and nothing changed) if it does not fit this way.
static int mc_overwrite(uint32_t driver, uint32_t to, uint32_t from, uint32_t renderer, uint32_t bytes) {
    uint32_t at[MC_REFS], was[MC_REFS]; uint8_t type[MC_REFS]; unsigned refs = 0;
    const unsigned count = mc_load16(renderer + 14);
    if (mc_load(to) || mc_load(to + 32) || mc_load(to + 36)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t def = mc_def(renderer, i); const unsigned t = mc_load8(def + 6);
        if (t != 11 && t != 19 && (t < 13 || t > 16)) continue;
        const uint32_t offset = mc_load(def + 12), n = mc_load16(def + 8);
        for (uint32_t k = 0; k < n; ++k) {
            if (refs == MC_REFS || offset + k * 4 + 4 > bytes) return 0;
            at[refs] = 40 + offset + k * 4; was[refs] = mc_load(to + at[refs]); type[refs] = (uint8_t)t;
            if (t == 11 && !was[refs] != !mc_load(from + at[refs])) return 0;      // a matrix to allocate or free
            ++refs;
        }
    }
    mc_destroyed(driver, to);
    if (mc_load(to + 28) != mc_load(from + 28)) {
        const uint32_t name = mc_load(from + 28);
        if (name) mc_add_ref(name);
        mc_drop_name(to + 28);
        mc_store(to + 28, name);
    }
    if (count) mc_copy(to + 40, from + 40, bytes);
    for (unsigned i = 0; i < refs; ++i) {
        const uint32_t now = mc_load(to + at[i]);
        if (type[i] == 11) { mc_store(to + at[i], was[i]); if (now) mc_copy(was[i], now, 65); }
        else if (now != was[i]) {
            if (now) mc_add_ref(type[i] == 19 ? now : now + 4);
            if (was[i]) { if (type[i] == 19) mc_drop_light(was[i]); else mc_drop_texture(was[i]); }
        }
    }
    return 1;
}
static void mc_state(uint32_t to, uint32_t from) {
    mc_store8(to + 8, mc_load8(from + 8)); mc_store(to + 12, mc_load(from + 12));
    mc_store(to + 16, mc_load(from + 16)); mc_store8(to + 20, mc_load8(from + 20));
}
// What setMaterial does from 0x7780c4 to 0x778130: drop the driver's copy, copy this material. 0: left to the engine.
static int mc_replace(uint32_t driver, uint32_t from, uint32_t pass) {
    const uint32_t renderer = from ? mc_load(from + 4) : 0;
    if (!renderer) return 0;
    const uint32_t bytes = mc_load(renderer + 20), need = bytes + 44 + mc_load8(renderer + 16) * 4u;
    uint32_t to = mc_load(driver + 280);
    if (to && mc_load(to + 4) == renderer && mc_overwrite(driver, to, from, renderer, bytes)) { mc_state(to, from); ++mc_same; }
    else {
        if (to) mc_destruct(to);
        if (to && to == mc_block && need <= mc_room) ++mc_other;
        else {
            if (to) mc_free(to);
            mc_room = need > MC_ROOM ? need : MC_ROOM;
            mc_block = to = mc_alloc(mc_room); ++mc_new;
            if (!to) { mc_store(driver + 280, 0); mc_store(driver + 284, 0); return 0; }
        }
        const uint32_t name = mc_load(from + 28);
        mc_store(to, 0); mc_store(to + 4, renderer); mc_add_ref(renderer);
        mc_state(to, from);
        if (name) mc_add_ref(name);
        mc_store(to + 28, name); mc_store(to + 32, 0); mc_store(to + 36, 0); mc_store(to + 24, to + 40 + bytes);
        mc_init(to, from + 40, from + 40 + bytes);
        mc_store(driver + 280, to);
    }
    mc_store8(driver + 288, pass); mc_store(driver + 284, from);
    mc_clean(from, pass);
    return 1;
}
