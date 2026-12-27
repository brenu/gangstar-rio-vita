/* Keeps the name index of gangstar_name_index.h in step with the game's object
 * lists and answers GameObjectList::GetGameObjectByName from it.
 *
 * Every change to a list goes through GameObjectList::Add, Remove or Clear, and
 * an object already in a list is only renamed by LevelObject::SetName; all four
 * are hooked before the game creates its first list. With
 * GANGSTAR_NAME_INDEX_CHECK every answer is compared with the engine's own walk. */
#include "gangstar_name_index.h"
#ifdef __vita__
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <psp2/kernel/threadmgr.h>
#include <so_util/so_util.h>
#include <stdatomic.h>
extern so_module so_mod;

static RioNameIndex names;
static RioReactors reactors;
static uintptr_t ignores_despawn;      // LevelObject::notifyDespawned, which is empty
static uintptr_t compares_despawn;     // GameObject::notifyDespawned: "if (this->+260 == object) this->+260 = 0"
static unsigned despawns, told, order_errors;
static atomic_flag names_lock = ATOMIC_FLAG_INIT;
static unsigned lookups, hits, mismatches;

static void lock(void) { while (atomic_flag_test_and_set_explicit(&names_lock, memory_order_acquire)) sceKernelDelayThread(20); }
static void unlock(void) { atomic_flag_clear_explicit(&names_lock, memory_order_release); }

// LevelObject: name characters at +48, its description at +76.
static const char *name_of(uintptr_t object) { return *(const char *const *)(object + 48); }

// The object's own notifyDespawned: slot 228 of its virtual table.
static uintptr_t despawn_handler(uintptr_t object) { return *(const uintptr_t *)(*(const uintptr_t *)object + 228); }
static uintptr_t (*remove_original)(uintptr_t, uintptr_t);
static void (*clear_original)(uintptr_t);
static uintptr_t (*find_original)(uintptr_t, const char *, uint32_t, uint32_t);
static uint32_t (*assign_name)(uintptr_t, const char *);   // std::string::operator=(char const *)

// GameObjectList::Add, whole: append to the list (first +8, last +12) through the
// object's links (previous +16, next +20, list +52). Its entry cannot be moved.
#define FIELD(p, offset) (*(uintptr_t *)((p) + (offset)))
static void append(uintptr_t list, uintptr_t object) {
    if (!FIELD(list, 8)) { FIELD(list, 8) = FIELD(list, 12) = object; FIELD(object, 52) = list; return; }
    const uintptr_t last = FIELD(list, 12), next = FIELD(last, 20);
    if (next) { FIELD(next, 16) = object; FIELD(object, 20) = next; }
    FIELD(last, 20) = object; FIELD(object, 16) = last;
    FIELD(list, 12) = object; FIELD(object, 52) = list;
}
static void h_add(uintptr_t list, uintptr_t object, uint32_t arg) {
    (void)arg;
    lock();
    append(list, object);
    rio_name_index_add(&names, list, object, name_of(object));
    if (ignores_despawn) {
        const uintptr_t handler = despawn_handler(object);
        if (handler != ignores_despawn) rio_reactors_add(&reactors, list, object, compares_despawn && handler == compares_despawn);
    }
    unlock();
}
static uintptr_t h_remove(uintptr_t list, uintptr_t object) {
    lock();
    uintptr_t next = remove_original(list, object);
    rio_name_index_remove(&names, object);
    rio_reactors_remove(&reactors, object);
    unlock();
    return next;
}
static void h_clear(uintptr_t list) {
    lock(); rio_name_index_clear(&names, list); rio_reactors_clear(&reactors, list); unlock();
    clear_original(list);   // destroys the objects, which may call back into the lists
}
static uint32_t h_set_name(uintptr_t object, const char *name) {
    lock();
    uint32_t result = assign_name(object + 48, name);
    rio_name_index_rename(&names, object, name_of(object));
    unlock();
    return result;
}
static uintptr_t h_find(uintptr_t list, const char *name, uint32_t arg, uint32_t renew) {
    if (names.full || !name) return find_original(list, name, arg, renew);
    lock();
    uintptr_t found = rio_name_index_find(&names, list, name, name_of);
    ++lookups; hits += found != 0;
    unlock();
#ifdef GANGSTAR_NAME_INDEX_CHECK
    uintptr_t expected = find_original(list, name, arg, 0);
    if (expected != found && ++mismatches <= 40)
        l_warn("RIO_NAME_INDEX mismatch name=%s list=%x index=%x engine=%x", name, (unsigned)list, (unsigned)found, (unsigned)expected);
    found = expected;
#endif
    // Objects of kind 4 may be replaced by a fresh copy on request: the engine does that itself.
    if (found && renew && *(const uint32_t *)(*(const uintptr_t *)(found + 76) + 16) == 4)
        return find_original(list, name, arg, renew);
    return found;
}

/* The five loops of LevelObject::notifyLevelObjectOfDespawn: tell the objects of
 * every list, in the engine's order, that this one is leaving. Returns 0 to let the engine do it. */
int gangstar_despawn_notify(uintptr_t object) {
    static const uint8_t order[5] = {0, 2, 4, 1, 3};
    if (reactors.full) return 0;
    const uintptr_t manager = *(const uintptr_t *)(object + 12);
    ++despawns;
    for (unsigned k = 0; k < 5; ++k) {
        const uintptr_t list = manager + 76 + 16u * order[k];
#ifdef GANGSTAR_NAME_INDEX_CHECK
        RioReactorCursor check = {0};
        lock();
        for (uintptr_t o = *(const uintptr_t *)(list + 8); o; o = *(const uintptr_t *)(o + 20))
            if (despawn_handler(o) != ignores_despawn && rio_reactors_next(&reactors, list, &check) != o) ++order_errors;
        if (rio_reactors_next(&reactors, list, &check)) ++order_errors;
        for (unsigned i = 0; i < reactors.count; ++i)
            if (reactors.entry[i].list == list && reactors.entry[i].simple != (despawn_handler(reactors.entry[i].object) == compares_despawn)) ++order_errors;
        unlock();
#endif
        RioReactorCursor cursor = {0};
        for (;;) {
            uintptr_t next;
            lock();
            while ((next = rio_reactors_next(&reactors, list, &cursor)) && reactors.entry[cursor.at - 1].simple) {
                uintptr_t *kept = (uintptr_t *)(next + 260);
                if (*kept == object) *kept = 0;
                ++told;
            }
            unlock();
            if (!next) break;
            ++told;
            ((void (*)(uintptr_t, uintptr_t))despawn_handler(next))(next, object);
        }
    }
    return 1;
}
uintptr_t gangstar_despawn_loops, gangstar_despawn_rest;
/* Replaces the function's first two instructions, "push {r4, r5, r6, lr}; mov r1, #0".
 * The rest (the player and the side mission) stays the engine's: it wants the object in r4. */
__attribute__((naked, target("arm"))) void gangstar_despawn_thunk(void) {
    __asm__ volatile(
        "push   {r4, r5, r6, lr}\n"
        "mov    r4, r0\n"
        "bl     gangstar_despawn_notify\n"
        "cmp    r0, #0\n"
        "mov    r0, r4\n"
        "mov    r1, #0\n"
        "ldreq  ip, =gangstar_despawn_loops\n"
        "ldrne  ip, =gangstar_despawn_rest\n"
        "ldr    pc, [ip]\n"
        ".ltorg\n");
}

static uintptr_t trampoline(uintptr_t address) {
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    for (unsigned i = 0; i < 2; ++i)   // ldr rX, [pc, #n]: the trampoline carries the constant
        if ((words[i] & 0x0fff0000u) == 0x059f0000u) memcpy(&literals[i], (void *)(address + i * 4 + 8 + (words[i] & 0xfffu)), 4);
    if (!rio_startup_trampoline(code, address, words, literals)) return 0;
    uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) return 0;
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    return target;
}

void gangstar_name_index_install(void) {
    static const struct { const char *symbol; uint32_t head[2]; } wanted[] = {
        {"_ZN14GameObjectList6RemoveEP11LevelObject", {0xe5913014, 0xe1a02000}},
        {"_ZN14GameObjectList5ClearEv", {0xe92d4070, 0xe5903008}},
        {"_ZNK14GameObjectList19GetGameObjectByNameEPKcbb", {0xe92d40f0, 0xe59f40b4}},
    };
    uintptr_t at[3], original[3];
    for (unsigned i = 0; i < 3; ++i) {
        at[i] = so_symbol(&so_mod, wanted[i].symbol);
        if (!at[i] || memcmp((void *)at[i], wanted[i].head, 8)) { l_warn("Gangstar: %s not recognised; name index off", wanted[i].symbol); return; }
    }
    // GameObjectList::Add with the InsertAfter it falls into: replaced whole, so all of it must match.
    static const uint32_t add_code[] = {0xe590c008, 0xe35c0000, 0x05801008, 0x0580100c, 0x05810034, 0x012fff1e, 0xe590200c, 0xeaffffff,
        0xe5923014, 0xe3530000, 0x15831010, 0x15813014, 0xe5821014, 0xe5812010, 0xe590300c, 0xe1530002, 0x0580100c, 0xe5810034, 0xe12fff1e};
    uintptr_t add = so_symbol(&so_mod, "_ZN14GameObjectList3AddEP11LevelObjectb");
    if (!add || memcmp((void *)add, add_code, sizeof(add_code))) { l_warn("Gangstar: GameObjectList::Add not recognised; name index off"); return; }
    // LevelObject::SetName is "add r0, r0, #48; b std::string::operator=": call that directly.
    uintptr_t set_name = so_symbol(&so_mod, "_ZN11LevelObject7SetNameEPKc");
    if (!set_name || ((const uint32_t *)set_name)[0] != 0xe2800030 || (((const uint32_t *)set_name)[1] >> 24) != 0xea) {
        l_warn("Gangstar: LevelObject::SetName not recognised; name index off"); return;
    }
    int32_t jump = (int32_t)(((const uint32_t *)set_name)[1] << 8) >> 6;
    assign_name = (void *)(set_name + 4 + 8 + jump);
    for (unsigned i = 0; i < 3; ++i)
        if (!(original[i] = trampoline(at[i]))) { l_warn("Gangstar: no trampoline; name index off"); return; }
    remove_original = (void *)original[0]; clear_original = (void *)original[1]; find_original = (void *)original[2];
    rio_name_index_init(&names);
    static const uint32_t despawn_head[] = {0xe92d4070, 0xe3a01000, 0xe1a04000, 0xe590000c}, despawn_rest[] = {0xe59f3024, 0xe1a01004, 0xe79f3003, 0xe5933000};
    uintptr_t despawn = so_symbol(&so_mod, "_ZN11LevelObject26notifyLevelObjectOfDespawnEv");
    uintptr_t empty = so_symbol(&so_mod, "_ZN11LevelObject15notifyDespawnedEPS_");
    if (despawn && empty && *(const uint32_t *)empty == 0xe12fff1e && !memcmp((void *)despawn, despawn_head, sizeof(despawn_head)) &&
        !memcmp((void *)(despawn + 0x10c), despawn_rest, sizeof(despawn_rest))) {
        ignores_despawn = empty;
        static const uint32_t compare_code[] = {0xe5903104, 0xe1530001, 0x03a03000, 0x05803104, 0xe12fff1e};
        const uintptr_t compare = so_symbol(&so_mod, "_ZN10GameObject15notifyDespawnedEP11LevelObject");
        if (compare && !memcmp((void *)compare, compare_code, sizeof(compare_code))) compares_despawn = compare;
        gangstar_despawn_loops = despawn + 8; gangstar_despawn_rest = despawn + 0x10c;
        hook_addr(despawn, (uintptr_t)gangstar_despawn_thunk);
    } else l_warn("Gangstar: despawn notification not recognised; left to the engine");
    hook_addr(add, (uintptr_t)h_add); hook_addr(at[0], (uintptr_t)h_remove);
    hook_addr(at[1], (uintptr_t)h_clear); hook_addr(set_name, (uintptr_t)h_set_name);
    hook_addr(at[2], (uintptr_t)h_find);
}
void gangstar_name_index_report(void) {
    l_warn("RIO_NAME_INDEX objects=%u peak=%u full=%u lookups=%u hits=%u mismatches=%u reactors=%u despawns=%u told=%u order_errors=%u", names.used, names.peak, names.full, lookups, hits, mismatches,
        reactors.count, despawns, told, order_errors);
    lookups = hits = despawns = told = 0;
}
#endif
