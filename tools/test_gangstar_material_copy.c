// Writing the driver's material copy in place, against a transcription of destroy, free, allocate and construct.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WORLD 262144u
static uint8_t memory[2][WORLD]; static unsigned side, live[2], broken;
static uint32_t mc_load(uint32_t a) { uint32_t v; assert(a && a + 4 <= WORLD && !(a & 3)); memcpy(&v, memory[side] + a, 4); return v; }
static unsigned mc_load16(uint32_t a) { uint16_t v; assert(a && a + 2 <= WORLD); memcpy(&v, memory[side] + a, 2); return v; }
static unsigned mc_load8(uint32_t a) { assert(a && a < WORLD); return memory[side][a]; }
static void mc_store(uint32_t a, uint32_t v) { assert(a && a + 4 <= WORLD && !(a & 3)); memcpy(memory[side] + a, &v, 4); }
static void mc_store8(uint32_t a, uint32_t v) { assert(a && a < WORLD); memory[side][a] = (uint8_t)v; }
static void mc_store16(uint32_t a, uint32_t v) { const uint16_t h = (uint16_t)v; memcpy(memory[side] + a, &h, 2); }
static void mc_copy(uint32_t to, uint32_t from, uint32_t n) { assert(to + n <= WORLD && from + n <= WORLD); memcpy(memory[side] + to, memory[side] + from, n); }
static void mc_add_ref(uint32_t c) { mc_store(c, mc_load(c) + 1); }
static void drop(uint32_t c) { assert((int32_t)mc_load(c) > 0); mc_store(c, mc_load(c) - 1); }   // 0 stands for destroyed
static void mc_drop_texture(uint32_t t) { drop(t + 4); }
static void mc_drop_light(uint32_t l) { drop(l); }
static void mc_drop_name(uint32_t at) { if (mc_load(at)) drop(mc_load(at)); }
static void mc_destroyed(uint32_t d, uint32_t m) {
    if (mc_load(d + 216) == m) { mc_store(d + 212, 0); mc_store(d + 216, 0); mc_store8(d + 236, 255); }
    if (mc_load(d + 220) == m) { mc_store(d + 220, 0); mc_store8(d + 237, 255); }
}
enum { DRIVER = 1024, TEXTURES = 2048, LIGHTS = 4096, NAMES = 5120, RENDERERS = 6144, MATERIALS = 10240, POOL = 32768, HEAP = 229376 };
static uint32_t pool(void) { for (uint32_t a = POOL; a < HEAP; a += 80) if (!mc_load(a + 76)) { mc_store(a + 76, 1); ++live[side]; return a; } abort(); }
static void unpool(uint32_t a) { assert(mc_load(a + 76) == 1); mc_store(a + 76, 0); --live[side]; }
static uint32_t mc_alloc(uint32_t n) { for (uint32_t a = HEAP; a < WORLD; a += 4096) if (!mc_load(a + 4092)) { assert(n <= 4092); mc_store(a + 4092, 1); ++live[side]; return a; } abort(); }
static void mc_free(uint32_t a) { assert(mc_load(a + 4092) == 1); mc_store(a + 4092, 0); --live[side]; }
static void each(uint32_t m, int grab) {
    const uint32_t r = mc_load(m + 4);
    for (unsigned i = 0; i < mc_load16(r + 14); ++i) {
        const uint32_t def = mc_load(r + 32) + i * 16, t = mc_load8(def + 6);
        for (unsigned k = 0; k < mc_load16(def + 8); ++k) {
            const uint32_t at = m + 40 + mc_load(def + 12) + k * 4;
            if (t != 11 && t != 19 && !(t >= 13 && t <= 16)) break;
            const uint32_t v = mc_load(at);
            if (!v) continue;
            if (t == 11) { if (grab) { const uint32_t a = pool(); mc_copy(a, v, 65); mc_store(at, a); } else { unpool(v); mc_store(at, 0); } }
            else if (grab) mc_add_ref(t == 19 ? v : v + 4);
            else { mc_store(at, 0); if (t == 19) mc_drop_light(v); else mc_drop_texture(v); }
        }
    }
}
static void mc_init(uint32_t m, uint32_t from, uint32_t state) {
    (void)state; const uint32_t r = mc_load(m + 4);
    if (mc_load16(r + 14)) { mc_copy(m + 40, from, mc_load(r + 20)); each(m, 1); }
}
static void mc_destruct(uint32_t m) { each(m, 0); mc_destroyed(DRIVER, m); drop(mc_load(m + 28)); drop(mc_load(m + 4)); }
static void mc_clean(uint32_t m, uint32_t pass) { mc_store(m + 12, mc_load(m + 12) & ~(1u << (pass & 31))); }
#include "../source/gangstar_material_copy.h"
static void engine(uint32_t d, uint32_t from, uint32_t pass) {
    const uint32_t old = mc_load(d + 280);
    if (old) { mc_destruct(old); mc_free(old); }
    const uint32_t r = mc_load(from + 4), bytes = mc_load(r + 20), m = mc_alloc(bytes + 44 + mc_load8(r + 16) * 4);
    mc_store(m, 0); mc_store(m + 4, r); mc_add_ref(r);
    mc_store8(m + 8, mc_load8(from + 8)); mc_store(m + 12, mc_load(from + 12)); mc_store(m + 16, mc_load(from + 16)); mc_store8(m + 20, mc_load8(from + 20));
    mc_store(m + 28, mc_load(from + 28)); mc_add_ref(mc_load(from + 28)); mc_store(m + 32, 0); mc_store(m + 36, 0);
    mc_store(m + 24, m + 40 + bytes); mc_init(m, from + 40, 0);
    mc_store(d + 280, m); mc_store8(d + 288, pass); mc_store(d + 284, from); mc_clean(from, pass);
}
static unsigned pick(unsigned n) { return (unsigned)rand() % n; }
#define R(i) (RENDERERS + (i) * 512u)
#define M(i) (MATERIALS + (i) * 1024u)
static uint32_t value(unsigned t) {
    if (t == 11) { if (!pick(6)) return 0; const uint32_t a = pool(); for (unsigned i = 0; i < 65; ++i) memory[side][a + i] = (uint8_t)rand(); return a; }
    if (t >= 13 && t <= 16) { if (!pick(6)) return 0; const uint32_t x = TEXTURES + pick(12) * 16; mc_add_ref(x + 4); return x; }
    if (t == 19) { if (!pick(6)) return 0; const uint32_t x = LIGHTS + pick(6) * 16; mc_add_ref(x); return x; }
    return (uint32_t)rand();
}
static void change(uint32_t m) {                        // one parameter of a source material
    const uint32_t r = mc_load(m + 4), def = mc_load(r + 32) + pick(mc_load16(r + 14)) * 16, t = mc_load8(def + 6);
    const uint32_t at = m + 40 + mc_load(def + 12) + pick(mc_load16(def + 8)) * 4, old = mc_load(at);
    if (old && t == 11) unpool(old);
    if (old && t >= 13 && t <= 16) mc_drop_texture(old);
    if (old && t == 19) mc_drop_light(old);
    mc_store(at, value(t)); mc_store(m + 12, (uint32_t)rand());
}
static void same_copy(void) {
    uint32_t a[2], r = 0;
    for (side = 0; side < 2; ++side) a[side] = mc_load(DRIVER + 280);
    side = 0; r = mc_load(a[0] + 4); side = 1; assert(mc_load(a[1] + 4) == r);
    const uint32_t bytes = mc_load(r + 20);
    side = 0; const uint32_t end = mc_load(a[0] + 24) - a[0]; side = 1; assert(mc_load(a[1] + 24) - a[1] == end);
    for (uint32_t o = 0; o < 40 + bytes; o += 4) {
        if (o == 24) continue;
        side = 0; uint32_t x = mc_load(a[0] + o); side = 1; uint32_t y = mc_load(a[1] + o);
        if (o == 8 || o == 20) { x &= 255; y &= 255; }
        if (x >= POOL && x < HEAP && y >= POOL && y < HEAP && !memcmp(memory[0] + x, memory[1] + y, 65)) continue;
        if (x != y) { broken = 1; return; }
    }
}
static unsigned run(unsigned rounds, int mistake) {
    static const uint8_t types[] = {0, 5, 11, 12, 13, 14, 16, 19}; unsigned done = 0;
    for (unsigned round = 0; round < rounds && !broken; ++round) {
        side = 0; memset(memory, 0, sizeof(memory)); live[0] = 0; mc_block = mc_room = 0;
        for (unsigned i = 0; i < 12; ++i) mc_store(TEXTURES + i * 16 + 4, 1 + pick(2));
        for (unsigned i = 0; i < 6; ++i) { mc_store(LIGHTS + i * 16, 1); mc_store(NAMES + i * 16, 1); }
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned count = 1 + pick(9); uint32_t bytes = 0;
            mc_store(R(i), 1); mc_store(R(i) + 32, R(i) + 64); mc_store16(R(i) + 14, count); mc_store8(R(i) + 16, pick(4));
            for (unsigned k = 0; k < count; ++k) {
                const uint32_t def = R(i) + 64 + k * 16, n = 1 + pick(!pick(20) ? 20 : 3);
                mc_store8(def + 6, types[pick(8)]); mc_store16(def + 8, n); mc_store(def + 12, bytes); bytes += n * 4;
            }
            mc_store(R(i) + 20, bytes);
        }
        for (unsigned i = 0; i < 12; ++i) {
            const uint32_t r = R(pick(4)), name = NAMES + pick(6) * 16;
            mc_store(M(i) + 4, r); mc_add_ref(r); mc_store(M(i) + 28, name); mc_add_ref(name);
            mc_store(M(i) + 8, (uint32_t)rand()); mc_store(M(i) + 12, (uint32_t)rand()); mc_store(M(i) + 16, (uint32_t)rand()); mc_store(M(i) + 20, (uint32_t)rand());
            for (unsigned k = 0; k < mc_load16(r + 14); ++k) {
                const uint32_t def = mc_load(r + 32) + k * 16;
                for (unsigned j = 0; j < mc_load16(def + 8); ++j) mc_store(M(i) + 40 + mc_load(def + 12) + j * 4, value(mc_load8(def + 6)));
            }
        }
        memcpy(memory[1], memory[0], WORLD); live[1] = live[0];
        for (unsigned step = 0; step < 30 && !broken; ++step, ++done) {
            const uint32_t from = M(pick(12)), pass = pick(8), seed = (uint32_t)rand();
            for (side = 0; side < 2; ++side) {
                srand(seed);
                if (pick(2)) change(from);
                const uint32_t old = mc_load(DRIVER + 280);
                if (old && !pick(3)) { mc_store(DRIVER + (pick(2) ? 216 : 220), old); mc_store(DRIVER + 212, 7); }
                if (side == 0) engine(DRIVER, from, pass); else { assert(mc_replace(DRIVER, from, pass)); if (mistake && step == 9) mc_add_ref(TEXTURES + 4); }
            }
            srand(seed ^ (uint32_t)round * 7919u ^ step);
            same_copy();
            for (uint32_t a = DRIVER; a < MATERIALS; a += 4)
                if (a != DRIVER + 280 && memcmp(memory[0] + a, memory[1] + a, 4)) broken = 1;     // the driver, every count
            for (unsigned i = 0; i < 12; ++i) if (memcmp(memory[0] + M(i), memory[1] + M(i), 28)) broken = 1;
            if (live[0] != live[1]) broken = 1;                                                  // nothing leaked
        }
    }
    return done;
}
int main(void) {
    const unsigned n = run(5000, 0); assert(!broken);
    assert(n == 150000 && mc_same > 20000 && mc_other > 50000 && mc_new >= 5000);
    printf("material copy: %u copies agree (%u same renderer, %u other, %u allocated)\n", n, mc_same, mc_other, mc_new);
    run(1, 1); assert(broken); puts("a deliberate extra reference is caught"); return 0;
}
