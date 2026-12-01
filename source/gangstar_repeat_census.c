/* Diagnostic (GANGSTAR_REPEAT_CENSUS): counts calls to expensive engine
 * functions per frame and how many repeat an earlier call of the same frame
 * with identical inputs (same object and arguments). Repeats are candidates for
 * a per-frame cache. Behaviour is unchanged: every call reaches the original. */
#ifdef GANGSTAR_REPEAT_CENSUS
#include "gangstar_startup_trampoline.h"
#include <psp2/kernel/processmgr.h>
#include <stdio.h>
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <stdint.h>
#include <string.h>
extern so_module so_mod;
int gangstar_wait_is_main(void);

enum { F_SKIN, F_MORPH, F_OVERRIDE, F_PHYS_UPDATE, F_HEIGHT_POS, F_HEIGHT_ID, F_TRAVERSE, F_HW_SKIN_CHECK, F_HW_SKIN_INIT, F_COUNT };
static const char *const names[F_COUNT] = {"skin", "morph", "override_vertex_streams", "physics_update",
    "get_height_pos", "get_height_id", "animate_traverse", "hw_skin_check", "hw_skin_init"};
static struct { uint64_t calls, repeats, other_thread; } stats[F_COUNT];
static unsigned frame_id = 1, frames;
#define SEEN_SLOTS 8192u
static struct { uint32_t frame; uint32_t hash; } seen[F_COUNT][SEEN_SLOTS];

static uint32_t mix(const uint32_t *w, unsigned n) {
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < n; ++i) { h ^= w[i]; h *= 16777619u; h ^= h >> 15; }
    return h ? h : 1;
}
// Notes one call; returns nothing. Identical keys in one frame count as repeats.
static void note(unsigned f, const uint32_t *key, unsigned n) {
    if (!gangstar_wait_is_main()) { ++stats[f].other_thread; return; }
    ++stats[f].calls;
    uint32_t h = mix(key, n), slot = h & (SEEN_SLOTS - 1);
    for (unsigned probe = 0; probe < 32; ++probe, slot = (slot + 1) & (SEEN_SLOTS - 1)) {
        if (seen[f][slot].frame != frame_id) { seen[f][slot].frame = frame_id; seen[f][slot].hash = h; return; }
        if (seen[f][slot].hash == h) { ++stats[f].repeats; return; }
    }
}
static inline uint32_t bits(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }

typedef uint32_t (*Fn4)(uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (*Fn5)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (*Fn11)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
static uintptr_t original[F_COUNT];

static int skin_draw_pending;
static uint32_t h_skin(uint32_t self, uint32_t id, uint32_t buffer, uint32_t mesh) {
    uint32_t k[] = {self, id, buffer, mesh}; note(F_SKIN, k, 4);
    if (gangstar_wait_is_main()) skin_draw_pending = 1;
    return ((Fn4)original[F_SKIN])(self, id, buffer, mesh);
}
static uint32_t h_morph(uint32_t self, uint32_t id, uint32_t a2, uint32_t a3) {
    uint32_t k[] = {self, id}; note(F_MORPH, k, 2);
    return ((Fn4)original[F_MORPH])(self, id, a2, a3);
}
static uint32_t h_override(uint32_t src, uint32_t streams, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5,
    uint32_t a6, uint32_t a7, uint32_t a8, uint32_t a9, uint32_t a10) {
    // streams is a reference to an intrusive_ptr: key on the object it holds.
    uint32_t k[] = {src, streams ? bits((const void *)streams) : 0, a2, a3, a5 ? bits((const void *)a5) : 0};
    note(F_OVERRIDE, k, 5);
#ifdef GANGSTAR_GPU_SKINNING
    { uint32_t gangstar_gpu_skin_batch_override_mask(uint32_t, uint32_t, uint32_t);
      a10 = gangstar_gpu_skin_batch_override_mask(a4, a5, a10); }
#endif
    return ((Fn11)original[F_OVERRIDE])(src, streams, a2, a3, a4, a5, a6, a7, a8, a9, a10);
}
static uint32_t h_phys_update(uint32_t self, uint32_t elapsed, uint32_t box, uint32_t a3) {
    uint32_t k[7] = {self};
    if (box) memcpy(k + 1, (const void *)box, 24);
    note(F_PHYS_UPDATE, k, 7);
    return ((Fn4)original[F_PHYS_UPDATE])(self, elapsed, box, a3);
}
static void note_height_pos_caller(uint32_t lr);
static uint32_t height_walk_triangles(void);
static void note_height_pos_walk(uint32_t self, uint32_t index, uint32_t lr, uint32_t triangles);
static uint32_t h_height_pos(uint32_t self, uint32_t position, uint32_t radius, uint32_t index, uint32_t limit) {
    uint32_t k[7] = {self, 0, 0, 0, radius, index, limit};
    if (position) memcpy(k + 1, (const void *)position, 12);
    note(F_HEIGHT_POS, k, 7);
    if (!gangstar_wait_is_main()) return ((Fn5)original[F_HEIGHT_POS])(self, position, radius, index, limit);
    uint32_t lr = (uint32_t)__builtin_return_address(0);
    note_height_pos_caller(lr);
    uint32_t before = height_walk_triangles();
    uint32_t result = ((Fn5)original[F_HEIGHT_POS])(self, position, radius, index, limit);
    note_height_pos_walk(self, index, lr, height_walk_triangles() - before);
    return result;
}
static uint32_t h_height_id(uint32_t self, uint32_t index, uint32_t position, uint32_t flag, uint32_t flag2) {
    uint32_t k[7] = {self, index, 0, 0, 0, flag, flag2};
    if (position) memcpy(k + 2, (const void *)position, 12);
    note(F_HEIGHT_ID, k, 7);
    return ((Fn5)original[F_HEIGHT_ID])(self, index, position, flag, flag2);
}
static uint32_t h_traverse(uint32_t self, uint32_t node, uint32_t a2, uint32_t a3) {
    uint32_t k[] = {node}; note(F_TRAVERSE, k, 1);
    return ((Fn4)original[F_TRAVERSE])(self, node, a2, a3);
}

/* CHardwareMatrixSkinTechnique::checkAvailabilityStatic(technique, bones):
 * the game asks every skinned material for a GPU-skinning technique. Log what
 * the check sees: passes, OR of the passes' attribute masks (needs
 * 0x30000000), the bone_matrices parameter (type 13) and its array size. */
static unsigned hw_logged, hw_true, hw_false;
static uint32_t hw_seen[256]; static unsigned hw_seen_count;
static uint32_t h_hw_skin_check(uint32_t technique, uint32_t bones, uint32_t a2, uint32_t a3) {
    uint32_t result = ((Fn4)original[F_HW_SKIN_CHECK])(technique, bones, a2, a3);
    if (result & 0xff) ++hw_true; else ++hw_false;
    // Each distinct technique once: the plain ones and any carrying skin attributes.
    for (unsigned i = 0; i < hw_seen_count; ++i) if (hw_seen[i] == technique) return result;
    if (hw_seen_count < 256) hw_seen[hw_seen_count++] = technique;
    if (hw_logged >= 96 || !technique) return result;
    ++hw_logged;
    unsigned passes = *(const uint8_t *)(technique + 4);
    uint32_t pass_array = *(const uint32_t *)(technique + 8), mask = 0, shader0 = 0;
    for (unsigned i = 0; i < passes && pass_array; ++i) {
        uint32_t shader = *(const uint32_t *)(pass_array + 52 * i + 32);
        if (!i) shader0 = shader;
        if (shader) mask |= *(const uint32_t *)(shader + 36);
    }
    int by_type = -1, by_name = -1; unsigned size_type = 0; uint32_t raw[4] = {0, 0, 0, 0};
    if (shader0) {
        static uint32_t (*id_by_type)(uint32_t, uint32_t, uint32_t, uint32_t);
        static uint32_t (*id_by_name)(uint32_t, const char *, uint32_t, uint32_t);
        if (!id_by_type) id_by_type = (void *)so_symbol(&so_mod,
            "_ZNK6glitch5video7IShader14getParameterIDENS0_23E_SHADER_PARAMETER_TYPEENS0_14E_SHADER_STAGEEt");
        if (!id_by_name) id_by_name = (void *)so_symbol(&so_mod,
            "_ZNK6glitch5video7IShader14getParameterIDEPKcNS0_14E_SHADER_STAGEEt");
        uint32_t params = *(const uint32_t *)(shader0 + 20);
        if (id_by_type) {
            uint32_t id = id_by_type(shader0, 13, 0, 0) & 0xffff;
            if (id != 0xffff) { by_type = (int)id; size_type = *(const uint16_t *)(params + id * 16 + 8); }
        }
        if (id_by_name) {
            static const char *const names_try[] = {"BoneMatrices", "bonematrices", "BoneMatrices[0]"};
            for (unsigned n = 0; n < 3 && by_name < 0; ++n) {
                uint32_t id = id_by_name(shader0, names_try[n], 0, 0) & 0xffff;
                if (id != 0xffff) { by_name = (int)id; memcpy(raw, (const void *)(params + id * 16), 16); }
            }
        }
    }
    l_info("RIO_HW_SKIN technique=%p bones=%u passes=%u attribute_mask=0x%x skin_attributes=%u type13_param=%d type13_size=%u "
        "bonematrices_by_name=%d entry=%08x,%08x,%08x,%08x result=%u",
        (void *)technique, (unsigned)bones, passes, (unsigned)mask, (mask & 0x30000000) == 0x30000000, by_type, size_type,
        by_name, (unsigned)raw[0], (unsigned)raw[1], (unsigned)raw[2], (unsigned)raw[3], (unsigned)(result & 0xff));
    return result;
}

/* CHardwareMatrixSkinTechnique::init(skin_buffer, mesh_buffer, driver, flag):
 * initProxyBuffer should create the skin's GPU weight/index buffer (SSkin+108)
 * from its CPU-side data (count SSkin+84, data SSkin+88, influences SSkin+112).
 * Log what the skin holds before and after, for the first calls. */
static unsigned hw_init_logged, hw_init_calls, hw_init_null;
static uint32_t h_hw_skin_init(uint32_t self, uint32_t skin_buffer, uint32_t mesh, uint32_t driver) {
    uint32_t skin = self ? *(const uint32_t *)(self + 4) : 0;
    uint32_t before = skin ? *(const uint32_t *)(skin + 108) : 0;
    uint32_t result = ((Fn4)original[F_HW_SKIN_INIT])(self, skin_buffer, mesh, driver);
    uint32_t after = skin ? *(const uint32_t *)(skin + 108) : 0;
    ++hw_init_calls; if (!after) ++hw_init_null;
    if (hw_init_logged < 48) {
        ++hw_init_logged;
        l_info("RIO_HW_INIT tech=%p skin=%p mesh=%p driver=%p buf108 %p->%p count84=%u data88=%p infl112=%u buf_size=%u result=%u",
            (void *)self, (void *)skin, (void *)mesh, (void *)driver, (void *)before, (void *)after,
            skin ? (unsigned)*(const uint32_t *)(skin + 84) : 0, skin ? (void *)*(const uint32_t *)(skin + 88) : NULL,
            skin ? (unsigned)*(const uint8_t *)(skin + 112) : 0, after ? (unsigned)*(const uint32_t *)(after + 12) : 0,
            (unsigned)result);
    }
    return result;
}

/* __assert2 is a no-op in the port; in this diagnostic build log each distinct
 * failing assertion site once (up to 64) so engine-detected errors show up. */
void gangstar_assert2_log(const char *file, int line, const char *function, const char *expression) {
    static uintptr_t sites[64]; static unsigned count;
    for (unsigned i = 0; i < count; ++i) if (sites[i] == (uintptr_t)file + (uintptr_t)line * 2654435761u) return;
    if (count >= 64) return;
    sites[count++] = (uintptr_t)file + (uintptr_t)line * 2654435761u;
    l_warn("RIO_ASSERT %s:%d %s: %s", file ? file : "?", line, function ? function : "?", expression ? expression : "?");
}


/* Height and collision census: how often each height/collision query runs on
 * the main thread, who calls it, how many triangles a top-level height query
 * reads, KD-tree nodes per query, and time spent in top-level height queries.
 * Wrappers take 4 register + 4 stack words and return r0:r1, which forwards
 * every signature here (extra stack words are ignored by the original). */
enum { H_SET_HEIGHT, H_TRI_POSITIONS, H_TRI_FROM_POS, H_QUERY_AABB, H_TRAVERSE_KD, H_HEIGHT_FOR_TRI,
    H_SEGMENT_A, H_SEGMENT_B, H_CLOSEST_POINT, H_INTERSECT, H_COUNT };
static const char *const height_names[H_COUNT] = {"set_height_attributes", "tri_heightmap_positions",
    "triangle_from_pos", "query_aabb_kdtree", "traverse_kdtree", "height_for_triangle", "segment_heightmap",
    "segment_heightmap_plane", "closest_point", "intersect_sphere_aabb"};
static const char *const height_symbols[H_COUNT] = {
    "_ZN16PhysicAttributes19SetHeightAttributesERKN6glitch4core8vector3dIfEER10PhysicInfofRi",
    "_ZNK11TriangleUID21getHeightmapPositionsERN6glitch4core8vector3dIfEES4_S4_",
    "_ZN16PhysicAttributes18GetTriangleFromPosERKN6glitch4core8vector3dIfEERf",
    "_ZN16PhysicAttributes15QueryAABBKdTreeEP10KDTreeNode",
    "_ZN16PhysicAttributes14TraverseKDTreeEP10KDTreeNodeff",
    "_ZN16PhysicAttributes23GetHeightForTriangleUIDEi11TriangleUIDP10PhysicInfoRKN6glitch4core8vector3dIfEEb",
    "_ZN16PhysicAttributes29IntersectSegmentWithHeightMapERKN6glitch4core8vector3dIfEES5_PS3_S6_b",
    "_ZN16PhysicAttributes29IntersectSegmentWithHeightMapER10PhysicInfoRKN6glitch4core7plane3dIfEERKNS3_8vector3dIfEESB_PS9_SC_",
    "_ZN16CollisionHelpers15getClosestPointERKN6glitch4core6line3dIfEERKNS1_8vector3dIfEE",
    "_Z9IntersectRKN6glitch4core8vector3dIfEEfRKNS0_8aabbox3dIfEE"};
typedef uint64_t (*Fn8)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
static uintptr_t height_original[H_COUNT];
static struct { uint64_t calls, top_calls, other_thread, top_us; } height_stats[H_COUNT];
static unsigned height_depth[H_COUNT];
#define CALLER_SLOTS 12
static struct { uint32_t offset; uint32_t calls; } height_callers[H_COUNT][CALLER_SLOTS];
// Inner work per top-level SetHeightAttributes / QueryAABBKdTree / TraverseKDTree call.
static uint32_t walk_triangles, walk_grid_lookups, walk_nodes;
static uint32_t walk_histogram[3][8];   // 0: triangles per height query, 1: nodes per AABB query, 2: nodes per KD ray
static uint64_t walk_totals[3];
static void note_caller(unsigned f, uint32_t lr) {
    uint32_t offset = lr - (uint32_t)so_mod.text_base;
    for (unsigned i = 0; i < CALLER_SLOTS; ++i) {
        if (height_callers[f][i].offset == offset) { ++height_callers[f][i].calls; return; }
        if (!height_callers[f][i].calls) { height_callers[f][i].offset = offset; height_callers[f][i].calls = 1; return; }
    }
}
static void histogram(unsigned h, uint32_t n) {
    unsigned b = 0; while (b < 7 && (1u << b) < n) ++b;   // buckets <=1, 2, 4, 8, 16, 32, 64, more
    ++walk_histogram[h][b]; walk_totals[h] += n;
}
#define TRACE_SLOTS 64
static struct { uint32_t slot, logged; } trace_slots[TRACE_SLOTS];
static unsigned trace_lines;
static void trace_long_walk(uint32_t slot, const uint32_t pos[3], uint32_t start, uint32_t end, uint32_t steps,
    uint32_t fallbacks, uint32_t result, uint32_t a3, uint32_t lr) {
    if (trace_lines >= 150) return;
    unsigned i = 0;
    for (; i < TRACE_SLOTS && trace_slots[i].slot && trace_slots[i].slot != slot; ++i) {}
    if (i == TRACE_SLOTS) return;
    if (!trace_slots[i].slot) trace_slots[i].slot = slot;
    if (trace_slots[i].logged >= 3) return;
    ++trace_slots[i].logged; ++trace_lines;
    float p[3], r; memcpy(p, pos, 12); memcpy(&r, &result, 4);
    l_info("RIO_HEIGHT_WALK ms=%u slot=%08x caller=%x pos=%.2f,%.2f,%.2f start=%08x end=%08x steps=%u kd=%u "
        "found=%d result=%.2f arg3=%08x", (unsigned)(sceKernelGetProcessTimeWide() / 1000), slot,
        lr - (uint32_t)so_mod.text_base, (double)p[0], (double)p[1], (double)p[2], start, end, steps, fallbacks,
        result != pos[2], (double)r, a3);
}
static uint64_t height_call(unsigned f, uint32_t lr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
    uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7) {
    Fn8 fn = (Fn8)height_original[f];
    if (!gangstar_wait_is_main()) { ++height_stats[f].other_thread; return fn(a0, a1, a2, a3, a4, a5, a6, a7); }
    ++height_stats[f].calls;
    if (f == H_TRI_POSITIONS) ++walk_triangles;
    else if (f == H_TRI_FROM_POS) ++walk_grid_lookups;
    else if (f == H_QUERY_AABB || f == H_TRAVERSE_KD) ++walk_nodes;
    int top = height_depth[f]++ == 0;
    uint64_t began = 0; uint32_t triangles = 0, grids = 0, nodes = 0;
    // Long-walk trace (SetHeightAttributes(this, pos, PhysicInfo&, ...)): slot, position, start/end
    // triangle, steps, KD fallbacks and whether a height was found (a miss returns pos.z unchanged).
    uint32_t trace_start = 0, trace_pos[3] = {0, 0, 0};
    if (top && f == H_SET_HEIGHT && a1 && a2) { trace_start = *(const uint32_t *)a2; memcpy(trace_pos, (const void *)a1, 12); }
    if (top) {
        ++height_stats[f].top_calls; note_caller(f, lr);
        began = sceKernelGetProcessTimeWide();
        triangles = walk_triangles; grids = walk_grid_lookups; nodes = walk_nodes;
    }
    uint64_t result = fn(a0, a1, a2, a3, a4, a5, a6, a7);
    --height_depth[f];
    if (top) {
        height_stats[f].top_us += sceKernelGetProcessTimeWide() - began;
        if (f == H_SET_HEIGHT) {
            uint32_t steps = walk_triangles - triangles, fallbacks = walk_grid_lookups - grids;
            histogram(0, steps);
            if (steps > 32 && a2) trace_long_walk(a2, trace_pos, trace_start, *(const uint32_t *)a2, steps, fallbacks,
                (uint32_t)result, a3, lr);
        }
        else if (f == H_QUERY_AABB) histogram(1, walk_nodes - nodes);
        else if (f == H_TRAVERSE_KD) histogram(2, walk_nodes - nodes);
    }
    return result;
}
#define HEIGHT_HOOK(F) static uint64_t h_##F(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, \
    uint32_t a5, uint32_t a6, uint32_t a7) { \
    return height_call(F, (uint32_t)__builtin_return_address(0), a0, a1, a2, a3, a4, a5, a6, a7); }
HEIGHT_HOOK(H_SET_HEIGHT) HEIGHT_HOOK(H_TRI_POSITIONS) HEIGHT_HOOK(H_TRI_FROM_POS) HEIGHT_HOOK(H_QUERY_AABB)
HEIGHT_HOOK(H_TRAVERSE_KD) HEIGHT_HOOK(H_HEIGHT_FOR_TRI) HEIGHT_HOOK(H_SEGMENT_A) HEIGHT_HOOK(H_SEGMENT_B)
HEIGHT_HOOK(H_CLOSEST_POINT) HEIGHT_HOOK(H_INTERSECT)
static void *const height_hooks[H_COUNT] = {h_H_SET_HEIGHT, h_H_TRI_POSITIONS, h_H_TRI_FROM_POS, h_H_QUERY_AABB,
    h_H_TRAVERSE_KD, h_H_HEIGHT_FOR_TRI, h_H_SEGMENT_A, h_H_SEGMENT_B, h_H_CLOSEST_POINT, h_H_INTERSECT};
// Callers of GetHeight(position), the census's own F_HEIGHT_POS hook.
static struct { uint32_t offset; uint32_t calls; } height_pos_callers[CALLER_SLOTS];
static void note_height_pos_caller(uint32_t lr) {
    uint32_t offset = lr - (uint32_t)so_mod.text_base;
    for (unsigned i = 0; i < CALLER_SLOTS; ++i) {
        if (height_pos_callers[i].offset == offset) { ++height_pos_callers[i].calls; return; }
        if (!height_pos_callers[i].calls) { height_pos_callers[i].offset = offset; height_pos_callers[i].calls = 1; return; }
    }
}
// Per GetHeight caller: triangles its walks read, long walks, and how often the
// PhysicInfo slot (object, index) it uses was last used by a different caller.
static struct { uint32_t offset, calls, triangles, long_walks, slot_switches, switch_triangles; } height_pos_walks[CALLER_SLOTS];
#define SLOT_OWNERS 256
static struct { uint32_t self, index, lr; } slot_owner[SLOT_OWNERS];
static uint32_t height_walk_triangles(void) { return walk_triangles; }
static void note_height_pos_walk(uint32_t self, uint32_t index, uint32_t lr, uint32_t triangles) {
    uint32_t offset = lr - (uint32_t)so_mod.text_base;
    unsigned h = ((self >> 4) * 2654435761u + index * 40503u) % SLOT_OWNERS;
    int switched = 0;
    for (unsigned probe = 0; probe < 8; ++probe, h = (h + 1) % SLOT_OWNERS) {
        if (slot_owner[h].self == self && slot_owner[h].index == index) { switched = slot_owner[h].lr != lr; slot_owner[h].lr = lr; break; }
        if (!slot_owner[h].self) { slot_owner[h].self = self; slot_owner[h].index = index; slot_owner[h].lr = lr; break; }
    }
    for (unsigned i = 0; i < CALLER_SLOTS; ++i) {
        if (height_pos_walks[i].calls && height_pos_walks[i].offset != offset) continue;
        height_pos_walks[i].offset = offset; ++height_pos_walks[i].calls; height_pos_walks[i].triangles += triangles;
        if (triangles > 16) ++height_pos_walks[i].long_walks;
        if (switched) { ++height_pos_walks[i].slot_switches; height_pos_walks[i].switch_triangles += triangles; }
        return;
    }
}
static uintptr_t census_trampoline(uintptr_t address, const char *name) {
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    for (unsigned i = 0; i < 2; ++i)
        if ((words[i] & 0xffff0000) == 0xe59f0000)
            memcpy(&literals[i], (void *)(address + 4 * i + 8 + (words[i] & 0xfff)), 4);
    if (!rio_startup_trampoline(code, address, words, literals)) { l_warn("RIO_HEIGHT %s prologue unsupported", name); return 0; }
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) { l_warn("RIO_HEIGHT patch arena full"); return 0; }
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    return target;
}
static void height_census_install(void) {
    unsigned installed = 0;
    for (unsigned f = 0; f < H_COUNT; ++f) {
        uintptr_t address = so_symbol(&so_mod, height_symbols[f]);
        if (!address || (address & 3)) { l_warn("RIO_HEIGHT %s not found", height_names[f]); continue; }
        uintptr_t trampoline = census_trampoline(address, height_names[f]);
        if (!trampoline) continue;
        height_original[f] = trampoline;
        hook_addr(address, (uintptr_t)height_hooks[f]);
        ++installed;
    }
    l_info("RIO_HEIGHT installed=%u of %u", installed, (unsigned)H_COUNT);
}
static void height_census_report(unsigned frame_count) {
    if (!frame_count) return;
    for (unsigned f = 0; f < H_COUNT; ++f) {
        l_info("RIO_HEIGHT fn=%s frames=%u calls=%llu top_calls=%llu top_us=%llu other_thread=%llu", height_names[f], frame_count,
            (unsigned long long)height_stats[f].calls, (unsigned long long)height_stats[f].top_calls,
            (unsigned long long)height_stats[f].top_us, (unsigned long long)height_stats[f].other_thread);
        char line[320]; int n = 0;
        for (unsigned i = 0; i < CALLER_SLOTS && height_callers[f][i].calls; ++i)
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %x:%u", (unsigned)height_callers[f][i].offset, (unsigned)height_callers[f][i].calls);
        if (n) l_info("RIO_HEIGHT callers fn=%s%s", height_names[f], line);
        memset(&height_stats[f], 0, sizeof(height_stats[f])); memset(height_callers[f], 0, sizeof(height_callers[f]));
    }
    { char line[320]; int n = 0;
      for (unsigned i = 0; i < CALLER_SLOTS && height_pos_callers[i].calls; ++i)
          n += snprintf(line + n, sizeof(line) - (size_t)n, " %x:%u", (unsigned)height_pos_callers[i].offset, (unsigned)height_pos_callers[i].calls);
      if (n) l_info("RIO_HEIGHT callers fn=get_height_pos%s", line);
      memset(height_pos_callers, 0, sizeof(height_pos_callers)); }
    for (unsigned i = 0; i < CALLER_SLOTS && height_pos_walks[i].calls; ++i)
        l_info("RIO_HEIGHT walk_by_caller offset=%x calls=%u triangles=%u long_walks=%u slot_switches=%u switch_triangles=%u",
            (unsigned)height_pos_walks[i].offset, (unsigned)height_pos_walks[i].calls, (unsigned)height_pos_walks[i].triangles,
            (unsigned)height_pos_walks[i].long_walks, (unsigned)height_pos_walks[i].slot_switches, (unsigned)height_pos_walks[i].switch_triangles);
    memset(height_pos_walks, 0, sizeof(height_pos_walks));
    static const char *const walks[3] = {"triangles_per_height_query", "nodes_per_aabb_query", "nodes_per_kd_ray"};
    for (unsigned h = 0; h < 3; ++h) {
        l_info("RIO_HEIGHT walk=%s total=%llu le1=%u le2=%u le4=%u le8=%u le16=%u le32=%u le64=%u more=%u", walks[h],
            (unsigned long long)walk_totals[h], walk_histogram[h][0], walk_histogram[h][1], walk_histogram[h][2], walk_histogram[h][3],
            walk_histogram[h][4], walk_histogram[h][5], walk_histogram[h][6], walk_histogram[h][7]);
        memset(walk_histogram[h], 0, sizeof(walk_histogram[h])); walk_totals[h] = 0;
    }
}

static const struct { const char *symbol; void *hook; } targets[F_COUNT] = {
    {"_ZN6glitch7collada6detail22CSoftwareSkinTechnique4skinEjRNS0_11SSkinBufferEPNS_5scene11CMeshBufferE", h_skin},
    {"_ZN6glitch7collada13CMorphingMesh5morphEj", h_morph},
    {"_ZN6glitch4core21overrideVertexStreamsILb1ELb1EEEvPKhRKN5boost13intrusive_ptrIKNS_5video14CVertexStreamsEEEjjS3_RKNS5_IS7_EEPKNS6_9CMaterialEhPKNS6_12IVideoDriverEjj", h_override},
    {"_ZN16PhysicAttributes6UpdateEiN6glitch4core8aabbox3dIfEE", h_phys_update},
    {"_ZN16PhysicAttributes9GetHeightERKN6glitch4core8vector3dIfEEfif", h_height_pos},
    {"_ZN16PhysicAttributes9GetHeightEiRKN6glitch4core8vector3dIfEEbb", h_height_id},
    {"_ZN6glitch5scene42SAnimateAndUpdateAbsolutePositionTraversal8traverseEPNS0_10ISceneNodeE", h_traverse},
    {"_ZN6glitch7collada6detail28CHardwareMatrixSkinTechnique23checkAvailabilityStaticERKNS_5video10STechniqueEj", h_hw_skin_check},
    {"_ZN6glitch7collada6detail28CHardwareMatrixSkinTechnique4initERNS0_11SSkinBufferEPNS_5scene11CMeshBufferEPNS_5video12IVideoDriverEb", h_hw_skin_init},
};

void gangstar_repeat_census_install(void) {
    unsigned installed = 0;
    for (unsigned f = 0; f < F_COUNT; ++f) {
        uintptr_t address = so_symbol(&so_mod, targets[f].symbol);
        if (!address || (address & 3)) { l_warn("RIO_REPEAT %s not found", names[f]); continue; }
        uint32_t words[2], literals[2] = {0, 0}, code[6];
        memcpy(words, (void *)address, 8);
        for (unsigned i = 0; i < 2; ++i)
            if ((words[i] & 0xffff0000) == 0xe59f0000)   // ldr rd, [pc, #imm]: keep the loaded value
                memcpy(&literals[i], (void *)(address + 4 * i + 8 + (words[i] & 0xfff)), 4);
        if (!rio_startup_trampoline(code, address, words, literals)) { l_warn("RIO_REPEAT %s prologue unsupported", names[f]); continue; }
        uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
        if (target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) { l_warn("RIO_REPEAT patch arena full"); break; }
        so_mod.patch_head = target + sizeof(code);
        kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
        kuKernelFlushCaches((void *)target, sizeof(code));
        original[f] = target;
        hook_addr(address, (uintptr_t)targets[f].hook);
        ++installed;
    }
    l_info("RIO_REPEAT installed=%u of %u", installed, (unsigned)F_COUNT);
    height_census_install();
}

void gangstar_repeat_census_frame(void) { ++frame_id; ++frames; }

void gangstar_skin_census_report(void);
void gangstar_repeat_census_report(void) {
#ifdef GANGSTAR_GPU_SKINNING
    extern unsigned gangstar_gpu_skin_batch_dropped;
    l_info("RIO_HW_SKIN batches_without_skin_streams=%u", gangstar_gpu_skin_batch_dropped);
#endif
    l_info("RIO_HW_SKIN totals true=%u false=%u init_calls=%u init_without_buffer=%u", hw_true, hw_false, hw_init_calls, hw_init_null);
    gangstar_skin_census_report();
    height_census_report(frames);
    for (unsigned f = 0; f < F_COUNT; ++f) {
        l_info("RIO_REPEAT fn=%s frames=%u calls=%llu repeats=%llu other_thread=%llu", names[f], frames,
            (unsigned long long)stats[f].calls, (unsigned long long)stats[f].repeats, (unsigned long long)stats[f].other_thread);
        stats[f].calls = stats[f].repeats = stats[f].other_thread = 0;
    }
    frames = 0;
}
#endif

#ifdef GANGSTAR_REPEAT_CENSUS
/* Which GL programs draw CPU-skinned meshes, and whether the same programs
 * also draw unskinned geometry. A skin() call marks the next draw as skinned. */
#include <vitaGL.h>
#define SKIN_SLOTS 512
static struct { uint32_t shader, hash; } shader_hash[SKIN_SLOTS];
static struct { uint32_t program, vertex_hash, skinned, plain; } programs[SKIN_SLOTS];
static uint32_t fnv(const char *p, size_t n) { uint32_t h = 2166136261u; while (n--) { h ^= (uint8_t)*p++; h *= 16777619u; } return h; }
void gangstar_skin_census_source(uint32_t shader, const char *source, size_t bytes) {
    for (unsigned i = 0; i < SKIN_SLOTS; ++i)
        if (!shader_hash[i].shader || shader_hash[i].shader == shader) { shader_hash[i].shader = shader; shader_hash[i].hash = fnv(source, bytes); return; }
}
#ifdef GANGSTAR_GPU_SKINNING
#include <stdio.h>
static void skin_program_linked(GLuint program, uint32_t vertex_hash);
#endif
void gangstar_skin_census_link(uint32_t program) {
    GLuint shaders[4]; GLsizei count = 0;
    glGetAttachedShaders(program, 4, &count, shaders);
    uint32_t hash = 0;
    for (GLsizei k = 0; k < count; ++k) {
        GLint type = 0; glGetShaderiv(shaders[k], GL_SHADER_TYPE, &type);
        if (type != GL_VERTEX_SHADER) continue;
        for (unsigned i = 0; i < SKIN_SLOTS; ++i) if (shader_hash[i].shader == shaders[k]) hash = shader_hash[i].hash;
    }
#ifdef GANGSTAR_GPU_SKINNING
    skin_program_linked(program, hash);
#endif
    for (unsigned i = 0; i < SKIN_SLOTS; ++i)
        if (!programs[i].program || programs[i].program == program) { programs[i].program = program; programs[i].vertex_hash = hash; return; }
}
#ifdef GANGSTAR_GPU_SKINNING
/* GPU-skinning inputs as the engine sets them: which locations it asks for,
 * what vitaGL reports for the patched program, the first uploads, and the
 * skin attribute arrays at the first draws. Logged a bounded number of times. */
#define SKIN_UNIFORMS 64
static struct { GLint location; GLuint program; char name[24]; unsigned logged; } skin_uniforms[SKIN_UNIFORMS];
static unsigned skin_uniform_count, skin_draws_logged;
static uint32_t patched_programs[32]; static unsigned patched_program_count;
static int is_patched_program(GLuint program) {
    for (unsigned i = 0; i < patched_program_count; ++i) if (patched_programs[i] == program) return 1;
    return 0;
}
void gangstar_skin_uniform_location(GLuint program, const char *name, GLint location) {
    if (!name || !(strstr(name, "Bone") || strstr(name, "Weight") || strstr(name, "bone") || strstr(name, "weight"))) return;
    l_info("RIO_SKIN_UNIFORM lookup program=%u name=%s location=%d", (unsigned)program, name, (int)location);
    if (location == -1 || skin_uniform_count >= SKIN_UNIFORMS) return;
    for (unsigned i = 0; i < skin_uniform_count; ++i) if (skin_uniforms[i].location == location) return;
    skin_uniforms[skin_uniform_count].location = location; skin_uniforms[skin_uniform_count].program = program;
    snprintf(skin_uniforms[skin_uniform_count].name, sizeof(skin_uniforms[0].name), "%s", name);
    ++skin_uniform_count;
}
void gangstar_skin_uniform_value(const char *kind, GLint location, GLsizei count, const GLfloat *value, unsigned floats) {
    if (location == -1 || !value) return;
    for (unsigned i = 0; i < skin_uniform_count; ++i) {
        if (skin_uniforms[i].location != location) continue;
        if (skin_uniforms[i].logged >= 6) return;
        ++skin_uniforms[i].logged;
        float peak = 0.0f; unsigned total = (unsigned)(count > 0 ? count : 1) * floats;
        for (unsigned k = 0; k < total; ++k) { float a = value[k] < 0 ? -value[k] : value[k]; if (a > peak) peak = a; }
        l_info("RIO_SKIN_UNIFORM set %s program=%u %s count=%d first=%.3f,%.3f,%.3f,%.3f | %.3f,%.3f,%.3f,%.3f | %.3f,%.3f,%.3f,%.3f | %.3f,%.3f,%.3f,%.3f peak=%.3f",
            skin_uniforms[i].name, (unsigned)skin_uniforms[i].program, kind, (int)count,
            value[0], floats > 1 ? value[1] : 0, floats > 2 ? value[2] : 0, floats > 3 ? value[3] : 0,
            total > 4 ? value[4] : 0, total > 5 ? value[5] : 0, total > 6 ? value[6] : 0, total > 7 ? value[7] : 0,
            total > 8 ? value[8] : 0, total > 9 ? value[9] : 0, total > 10 ? value[10] : 0, total > 11 ? value[11] : 0,
            total > 12 ? value[12] : 0, total > 13 ? value[13] : 0, total > 14 ? value[14] : 0, total > 15 ? value[15] : 0, peak);
        return;
    }
}
static void skin_program_linked(GLuint program, uint32_t vertex_hash) {
    if (vertex_hash != 0x8ea385ceu && vertex_hash != 0xb34f8131u) return;
    if (patched_program_count < 32) patched_programs[patched_program_count++] = program;
    GLint uniforms = 0; glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
    for (GLint i = 0; i < uniforms; ++i) {
        char name[64] = {0}; GLint size = 0; GLenum type = 0;
        glGetActiveUniform(program, (GLuint)i, sizeof(name), NULL, &size, &type, name);
        if (strstr(name, "Bone") || strstr(name, "Weight"))
            l_info("RIO_SKIN_UNIFORM active program=%u name=%s type=0x%x size=%d", (unsigned)program, name, (unsigned)type, (int)size);
    }
    static const char *const attributes[] = {"SkinWeights", "SkinIndices"};
    for (unsigned a = 0; a < 2; ++a)
        l_info("RIO_SKIN_ATTRIB program=%u %s location=%d", (unsigned)program, attributes[a], (int)glGetAttribLocation(program, attributes[a]));
}
static void skin_draw_state(GLuint program) {
    if (skin_draws_logged >= 8 || !is_patched_program(program)) return;
    ++skin_draws_logged;
    static const char *const attributes[] = {"SkinWeights", "SkinIndices", "Vertex"};
    for (unsigned a = 0; a < 3; ++a) {
        GLint location = glGetAttribLocation(program, attributes[a]);
        GLint enabled = 0, size = 0, type = 0, normalized = 0, stride = 0;
        if (location >= 0) {
            glGetVertexAttribiv((GLuint)location, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
            glGetVertexAttribiv((GLuint)location, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
            glGetVertexAttribiv((GLuint)location, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
            glGetVertexAttribiv((GLuint)location, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &normalized);
            glGetVertexAttribiv((GLuint)location, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        }
        l_info("RIO_SKIN_DRAW program=%u skinned=%d %s location=%d enabled=%d size=%d type=0x%x normalized=%d stride=%d",
            (unsigned)program, skin_draw_pending, attributes[a], (int)location, (int)enabled, (int)size, (unsigned)type, (int)normalized, (int)stride);
    }
}
#endif
void gangstar_skin_census_draw(void) {
    if (!gangstar_wait_is_main()) return;
    GLint current = 0; glGetIntegerv(GL_CURRENT_PROGRAM, &current);
#ifdef GANGSTAR_GPU_SKINNING
    skin_draw_state((GLuint)current);
#endif
    int skinned = skin_draw_pending; skin_draw_pending = 0;
    for (unsigned i = 0; i < SKIN_SLOTS; ++i) {
        if (programs[i].program == (uint32_t)current) { if (skinned) ++programs[i].skinned; else ++programs[i].plain; return; }
        if (!programs[i].program) { programs[i].program = (uint32_t)current; if (skinned) ++programs[i].skinned; else ++programs[i].plain; return; }
    }
}
void gangstar_skin_census_report(void) {
    for (unsigned i = 0; i < SKIN_SLOTS && programs[i].program; ++i)
        if (programs[i].skinned)
            l_info("RIO_SKIN_PROGRAM program=%u vertex_fnv=%08x skinned_draws=%u plain_draws=%u",
                (unsigned)programs[i].program, (unsigned)programs[i].vertex_hash, (unsigned)programs[i].skinned, (unsigned)programs[i].plain);
}
#endif
