/* Height query memo: see gangstar_height_memo.h. */
#include "gangstar_height_memo.h"

#if defined(GANGSTAR_HEIGHT_MEMO) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
extern so_module so_mod;
int gangstar_wait_is_main(void);

typedef uint32_t (*SetHeightFn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
static uintptr_t original_set_height;
static RioHeightMemo memo;
static unsigned depth;   // SetHeightAttributes recurses through this hook

// SetHeightAttributes(this, const vector3d &pos, PhysicInfo &slot, float radius, int &steps) -> float
static uint32_t h_set_height(uint32_t self, uint32_t pos, uint32_t slot, uint32_t radius, uint32_t steps) {
    SetHeightFn original = (SetHeightFn)original_set_height;
    if (depth || !pos || !slot || !steps || !gangstar_wait_is_main()) {
        ++depth; uint32_t r = original(self, pos, slot, radius, steps); --depth; return r;
    }
    uint32_t key[3]; memcpy(key, (const void *)pos, sizeof(key));
    const RioHeightMemoEntry *hit = rio_height_memo_lookup(&memo, slot, key, radius, (const void *)slot);
    if (hit) { *(int32_t *)steps += (int32_t)hit->steps; return hit->result; }
    int32_t before = *(const int32_t *)steps;
    ++depth; uint32_t result = original(self, pos, slot, radius, steps); --depth;
    rio_height_memo_store(&memo, slot, key, radius, (const void *)slot, result,
        (uint32_t)(*(const int32_t *)steps - before));
    return result;
}

void gangstar_height_memo_report(void) {
    l_info("RIO_HEIGHT_MEMO hits=%u misses=%u refreshes=%u stored=%u", memo.hits, memo.misses, memo.refreshes,
        memo.stored);
    memo.hits = memo.misses = memo.refreshes = memo.stored = 0;
}

void gangstar_height_memo_install(void) {
    static const char symbol[] = "_ZN16PhysicAttributes19SetHeightAttributesERKN6glitch4core8vector3dIfEER10PhysicInfofRi";
    uintptr_t address = so_symbol(&so_mod, symbol);
    static const uint32_t expected[2] = {0xe92d4ff0, 0xed2d8b0c};   // push {r4-fp,lr}; vpush {d8-d13}
    if (!address || (address & 3) || memcmp((const void *)address, expected, 8)) {
        l_warn("Gangstar height memo: SetHeightAttributes prologue not recognised, memo off");
        return;
    }
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (!rio_startup_trampoline(code, address, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) {
        l_warn("Gangstar height memo: no room for the trampoline, memo off");
        return;
    }
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    original_set_height = target;
    hook_addr(address, (uintptr_t)h_set_height);
    l_info("Gangstar height memo installed");
}
#endif
