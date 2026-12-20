/* Static collision query memo: see gangstar_static_query.h. */
#include "gangstar_static_query.h"

#if defined(GANGSTAR_STATIC_QUERY_MEMO) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
extern so_module so_mod;
int gangstar_wait_is_main(void);

typedef struct { uint32_t *begin, *end, *cap; } UidVector;
typedef void (*UpdateFn)(uintptr_t, int32_t, const float *);
typedef void (*InsertFn)(UidVector *, uint32_t *, const uint32_t *);
static uintptr_t original_update;
static InsertFn insert_aux;
static float *query_box;          // the global box Update fills
static const float *margin;
static uintptr_t *root;           // PhysicAttributes::s_KDTree
static UidVector *list;           // the triangle list the walk appends to
static RioStaticQueryMemo memo;

static void append(uint32_t uid) {
    if (list->end != list->cap) { *list->end++ = uid; return; }
    insert_aux(list, list->end, &uid);
}

// Update(this, int dt, const aabbox3d<float> &box)
static void h_update(uintptr_t self, int32_t dt, const float *box) {
    if (!self || !box || !gangstar_wait_is_main()) { ((UpdateFn)original_update)(self, dt, box); return; }
    float key[6]; uint32_t m; memcpy(key, box, sizeof(key)); memcpy(&m, margin, 4);
    const RioStaticQueryEntry *hit = rio_static_query_lookup(&memo, self, *root, m, key);
    if (hit) {
        int32_t *timer = (int32_t *)(self + 156);
        if (*timer > 0) *timer -= dt;
        rio_static_query_grow(query_box, key, *margin);
        for (uint32_t i = 0; i < hit->count; ++i) append(hit->uids[i]);
        return;
    }
    float walked[6]; rio_static_query_enlarge(walked, key);
    size_t before = (size_t)(list->end - list->begin);
    ((UpdateFn)original_update)(self, dt, walked);
    size_t after = (size_t)(list->end - list->begin);
    rio_static_query_grow(query_box, key, *margin);   // leave the global as Update would for the real box
    rio_static_query_store(&memo, self, *root, m, walked, list->begin + before, (uint32_t)(after - before));
}

void gangstar_static_query_report(void) {
    l_info("RIO_STATIC_QUERY hits=%u misses=%u refreshes=%u walked=%u too_big=%u appended_from_memo=%u", memo.hits,
        memo.misses, memo.refreshes, memo.walked, memo.too_big, memo.appended);
    memo.hits = memo.misses = memo.refreshes = memo.walked = memo.too_big = memo.appended = 0;
}

// The address a PC-relative "ldr rX, [pc, rY]" GOT load at `at` reads, its literal at `literal`.
static uintptr_t got_value(uintptr_t at, uintptr_t literal) {
    return *(const uintptr_t *)(at + 8 + *(const uint32_t *)literal);
}

void gangstar_static_query_install(void) {
    uintptr_t update = so_symbol(&so_mod, "_ZN16PhysicAttributes6UpdateEiN6glitch4core8aabbox3dIfEE");
    uintptr_t query = so_symbol(&so_mod, "_ZN16PhysicAttributes15QueryAABBKdTreeEP10KDTreeNode");
    uintptr_t insert = so_symbol(&so_mod,
        "_ZNSt6vectorI11TriangleUID13GameAllocatorIS0_EE13_M_insert_auxEN9__gnu_cxx17__normal_iteratorIPS0_S3_EERKS0_");
    // Update (ELF 3e0718-3e07b4) and the start of QueryAABBKdTree, whose GOT reads are used below.
    static const uint32_t expected_update[] = {
        0xe590309c, 0xe3530000, 0xc0611003, 0xe59f307c, 0xc580109c, 0xed927a00, 0xe59f1074, 0xe79f3003,
        0xed837a00, 0xe79f1001, 0xedd17a00, 0xee774a67, 0xed927a01, 0xed837a01, 0xedd25a02, 0xedc35a02,
        0xed926a03, 0xed836a03, 0xedd26a04, 0xedc36a04, 0xed925a05, 0xe59f203c, 0xe79f2002, 0xe5920000,
        0xee376a86, 0xedc34a00, 0xee755ae7, 0xed836a03, 0xee776aa6, 0xedc35a02, 0xee376a85, 0xedc36a04,
        0xee777a67, 0xed836a05, 0xedc37a01, 0xea000276};
    static const uint32_t expected_query[] = {0xe92d4ff0, 0xe5d03000, 0xe59f6160, 0xe24dd014, 0xe2134001,
        0xe1a05000, 0xe08f6006};
    if (!update || !query || !insert || memcmp((void *)update, expected_update, sizeof(expected_update)) ||
        memcmp((void *)query, expected_query, sizeof(expected_query)) ||
        *(const uint32_t *)(query + 0xfc) != 0xe799000b) {     // ldr r0, [r9, fp]: the list's GOT slot
        l_warn("Gangstar static query memo: code not recognised, memo off");
        return;
    }
    query_box = (float *)got_value(update + 0x1c, update + 0x90);
    margin = (const float *)got_value(update + 0x24, update + 0x94);
    root = (uintptr_t *)got_value(update + 0x58, update + 0x98);
    uintptr_t got = query + 0x18 + 8 + *(const uint32_t *)(query + 0x170);         // r6 in QueryAABBKdTree
    list = (UidVector *)*(const uintptr_t *)(got + *(const uint32_t *)(query + 0x180));   // [r6 + fp]
    insert_aux = (InsertFn)insert;

    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)update, 8);
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, update, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) {
        l_warn("Gangstar static query memo: no trampoline, memo off");
        return;
    }
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    original_update = target;
    hook_addr(update, (uintptr_t)h_update);
    l_info("Gangstar static query memo installed");
}
#endif
