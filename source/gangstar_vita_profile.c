/* Applies source/gangstar_vita_profile.h to the game's selected phone profile.
 * Runs once on the initialization thread, from the customProfileForSpecialDevices
 * hook in patch.c, before the world, spawner or NPC manager read the profile. */
#include "gangstar_vita_profile.h"
#include "utils/logger.h"
#include <psp2/io/fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RIO_PROFILE_CONFIG DATA_PATH "perf.cfg"

#include <so_util/so_util.h>
#include <kubridge.h>
extern so_module so_mod;

/* lodTablePercent: GameObjectManager::LoadLodDesc calls OverrideLodDesc(this,
 * &profile->lodOverrides) once, right after reading the table (ELF 5db178).
 * That call is redirected here: the game's override runs first, then the
 * remaining static entries are scaled. */
static int lod_table_percent = 100;
static void (*override_lod_desc)(void *manager, const void *overrides);

static int lod_address_ok(uint32_t p) { return p >= 0x81000000u && p < 0xa0000000u; }
// libstdc++ COW string: the field points at the characters, the length is 12 bytes before.
static int lod_name(uint32_t field, char out[32]) {
    uint32_t text; memcpy(&text, (void *)(uintptr_t)field, 4);
    if (!lod_address_ok(text)) return 0;
    int32_t length; memcpy(&length, (void *)(uintptr_t)(text - 12), 4);
    if (length <= 0 || length >= 32) return 0;
    memcpy(out, (void *)(uintptr_t)text, (size_t)length); out[length] = 0;
    return 1;
}
static int lod_vector(uint32_t field, uint32_t *first, uint32_t *count, uint32_t stride, uint32_t limit) {
    uint32_t b, e; memcpy(&b, (void *)(uintptr_t)field, 4); memcpy(&e, (void *)(uintptr_t)(field + 4), 4);
    if (b == e) { *first = b; *count = 0; return 1; }
    if (!lod_address_ok(b) || e < b || (e - b) % stride || (e - b) / stride > limit) return 0;
    *first = b; *count = (e - b) / stride;
    return 1;
}
static void h_override_lod_desc(void *manager, const void *overrides) {
    override_lod_desc(manager, overrides);
    uint32_t table, entries, list, overridden;
    if (!lod_vector((uint32_t)(uintptr_t)manager + 0xb4, &table, &entries, 96, 64) ||
        !lod_vector((uint32_t)(uintptr_t)overrides, &list, &overridden, 28, 32)) {
        l_warn("RIO_VITA_PROFILE lodTablePercent=%d skipped: unexpected LOD table layout", lod_table_percent);
        return;
    }
    unsigned scaled = 0, skipped = 0;
    char names[160]; int used = 0; names[0] = 0;
    for (uint32_t i = 0; i < entries; ++i) {
        uint32_t entry = table + i * 96;
        char name[32];
        if (!lod_name(entry + 16, name) || !rio_profile_lod_table_entry(name)) continue;
        int is_override = 0;
        for (uint32_t j = 0; j < overridden && !is_override; ++j) {
            char other[32];
            is_override = lod_name(list + j * 28, other) && !strcmp(name, other);
        }
        if (is_override) continue;
        int ok = 1;
        for (uint32_t v = 20; v <= 32; v += 12) {
            uint32_t first, count;
            if (!lod_vector(entry + v, &first, &count, 4, 16)) { ok = 0; continue; }
            if (count && !rio_profile_scale_lod((float *)(uintptr_t)first, count, lod_table_percent)) ok = 0;
        }
        if (ok) {
            ++scaled;
            if (used < (int)sizeof(names) - 34) used += snprintf(names + used, sizeof(names) - (size_t)used, "%s%s", used ? "," : "", name);
        } else ++skipped;
    }
    l_warn("RIO_VITA_PROFILE lodTablePercent=%d entries=%u scaled=%u (%s) skipped=%u", lod_table_percent,
        (unsigned)entries, scaled, names, skipped);
}
static void lod_table_install(int percent) {
    uintptr_t load = so_symbol(&so_mod, "_ZN17GameObjectManager11LoadLodDescEv");
    uintptr_t override = so_symbol(&so_mod, "_ZN17GameObjectManager15OverrideLodDescERKSt6vectorIN7Structs12ALodOverrideE13GameAllocatorIS2_EE");
    // add r1, r1, #0x78 (the profile's override vector); bl OverrideLodDesc
    uintptr_t site = load + 0x1a0;
    uintptr_t veneer = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    uint32_t expected[2] = {0xe2811078, 0};
    if (load && override) expected[1] = 0xeb000000u | ((uint32_t)(((intptr_t)override - (intptr_t)(site + 8)) / 4) & 0x00ffffffu);
    intptr_t delta = (intptr_t)veneer - (intptr_t)(site + 8);
    if (!load || !override || memcmp((void *)(site - 4), expected, sizeof(expected)) ||
        veneer + 8 > so_mod.patch_base + so_mod.patch_size || delta < -33554432 || delta > 33554428) {
        l_warn("RIO_VITA_PROFILE lodTablePercent=%d skipped: LoadLodDesc not recognised", percent);
        return;
    }
    lod_table_percent = percent;
    override_lod_desc = (void (*)(void *, const void *))override;
    uint32_t code[2] = {0xe51ff004, (uint32_t)(uintptr_t)h_override_lod_desc};
    kuKernelCpuUnrestrictedMemcpy((void *)veneer, code, sizeof(code));
    kuKernelFlushCaches((void *)veneer, sizeof(code));
    so_mod.patch_head = veneer + sizeof(code);
    uint32_t branch = 0xeb000000u | ((uint32_t)(delta / 4) & 0x00ffffffu);
    kuKernelCpuUnrestrictedMemcpy((void *)site, &branch, sizeof(branch));
    kuKernelFlushCaches((void *)site, sizeof(branch));
}

void gangstar_vita_profile_apply(unsigned char *profile) {
    RioProfileSettings settings;
    rio_profile_defaults(&settings);
    // Optional user tuning; a missing file just means the built-in defaults.
    char text[2048];
    int length = 0;
    SceUID fd = sceIoOpen(RIO_PROFILE_CONFIG, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        while (length < (int)sizeof(text)) {
            int n = sceIoRead(fd, text + length, sizeof(text) - (unsigned)length);
            if (n <= 0) break;
            length += n;
        }
        sceIoClose(fd);
        rio_profile_parse(&settings, text, (size_t)length);
        if (settings.errors)
            l_warn("Gangstar perf.cfg: %u line(s) ignored (unknown key or bad value)", settings.errors);
    }
    int before[RIO_PROFILE_FIELD_COUNT], after[RIO_PROFILE_FIELD_COUNT];
    int changed = rio_profile_apply(profile, &settings, before, after);
    if (changed < 0) {
        l_warn("Gangstar Vita performance profile skipped: unexpected profile layout");
        return;
    }
#ifdef GANGSTAR_RELEASE_PERF_LOG
    l_warn("RIO_VITA_PROFILE effective_high=%d effective_low=%d maxSpawn=%d civilians=%d parked=%d vehicles=%d npc_distance=%d npc_per_frame=%d",
        after[0], after[1], after[2], after[3], after[4], after[5], after[6], after[7]);
#endif
    // Release builds keep this line: the stock despawn radii are not known yet.
    l_warn("RIO_VITA_PROFILE vehicleDespawnRadius=%d (stock %d) civilianDespawnRadius=%d (stock %d)",
        after[RIO_PROFILE_FIELD_COUNT - 2], before[RIO_PROFILE_FIELD_COUNT - 2],
        after[RIO_PROFILE_FIELD_COUNT - 1], before[RIO_PROFILE_FIELD_COUNT - 1]);
    {   // Release builds keep these: the stock streaming values are not known yet.
        int32_t add, safe, threshold[2];
        memcpy(threshold, profile + 0xe8, sizeof(threshold));
        int percent = settings.enabled ? settings.streaming_percent : 100;
        int ok = percent == 100 ? (rio_profile_scale_streaming(profile, 100, &add, &safe), 1) :
            rio_profile_scale_streaming(profile, percent, &add, &safe);
        int32_t now_add, now_safe; memcpy(&now_add, profile + RIO_PROFILE_STREAM_ADD, 4); memcpy(&now_safe, profile + RIO_PROFILE_STREAM_SAFE, 4);
        l_warn("RIO_VITA_PROFILE streamingRadiusPercent=%d add=%d (stock %d) safe=%d (stock %d) texMemThreshold=%d,%d%s",
            percent, now_add, add, now_safe, safe, threshold[0], threshold[1], ok ? "" : " (unexpected values, unchanged)");
    }
    if (settings.enabled && settings.lod_table_percent != 100) lod_table_install(settings.lod_table_percent);
    if (settings.enabled && settings.lod_percent != 100) {
        /* vector<ALodOverride> at +0x78; each entry (28 bytes) is a string and two
         * vector<float> (begin, end, capacity) at +4 and +16. */
        uint32_t begin, end; memcpy(&begin, profile + 0x78, 4); memcpy(&end, profile + 0x7c, 4);
        unsigned lists = 0, skipped = 0;
        int layout = begin >= 0x81000000u && begin < 0xa0000000u && end >= begin && (end - begin) % 28 == 0 &&
            (end - begin) / 28 <= 32;
        for (uint32_t entry = begin; layout && entry < end; entry += 28)
            for (unsigned v = 4; v <= 16; v += 12) {
                uint32_t first, last; memcpy(&first, (void *)(uintptr_t)(entry + v), 4); memcpy(&last, (void *)(uintptr_t)(entry + v + 4), 4);
                if (first == last) continue;
                if (first < 0x81000000u || first >= 0xa0000000u || last < first || (last - first) % 4 || (last - first) / 4 > 16) {
                    ++skipped; continue;
                }
                if (rio_profile_scale_lod((float *)(uintptr_t)first, (last - first) / 4, settings.lod_percent)) ++lists;
                else ++skipped;
            }
        l_warn("RIO_VITA_PROFILE lodDistancePercent=%d overrides=%u lists_scaled=%u skipped=%u%s", settings.lod_percent,
            layout ? (unsigned)((end - begin) / 28) : 0, lists, skipped, layout ? "" : " (unexpected layout, unchanged)");
    }
    l_info("RIO_VITA_PROFILE enabled=%d config=%s changed=%d", settings.enabled,
        fd >= 0 ? "perf.cfg" : "built-in", changed);
    for (unsigned i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i)
        l_info("RIO_VITA_PROFILE %s=%d (stock %d)", rio_profile_fields[i].key, after[i], before[i]);
    (void)after; (void)before;
}

#ifndef GANGSTAR_RELEASE_BUILD
#include <so_util/so_util.h>
#include <string.h>
extern so_module so_mod;
/* Diagnostic readback of the values the engine is actually using, not the
 * profile fields this file wrote. Offsets from the 1.2.1g library:
 *  - UpdateFarPlaneDistance (called from CCustomSceneManager::drawAll every
 *    frame) converts profile +0x5c/+0x60 into two floats right after gPhonePerf
 *    (gPhonePerf+0x5c / +0x60); GetHiResFarPlaneDistance and drawAll read them.
 *  - NPCRoundRobinManager::UpdateProperties copies profile +0xbc into
 *    gNumberOfNPCPerFrame and (float)profile +0xb8 into the next word; the
 *    "test skippable animation" flag is the byte before it, and m_Instance is
 *    non-null once the manager exists. */
void gangstar_vita_profile_report(void) {
    static uintptr_t perf, npc_budget, npc_active, npc_instance;
    static int resolved;
    if (!resolved) {
        resolved = 1;
        perf = so_symbol(&so_mod, "gPhonePerf");
        npc_budget = so_symbol(&so_mod, "gNumberOfNPCPerFrame");
        npc_active = so_symbol(&so_mod, "gRoundRobinManagerActivated");
        npc_instance = so_symbol(&so_mod, "_ZN20NPCRoundRobinManager10m_InstanceE");
    }
    if (!perf || !npc_budget || !npc_active || !npc_instance) {
        l_info("RIO_VITA_PROFILE_LIVE unavailable=1");
        return;
    }
    unsigned char *profile; memcpy(&profile, (void *)perf, sizeof(profile));
    int32_t high = 0, low = 0, npc_per_frame_profile = 0, npc_distance_profile = 0;
    if (profile) {
        memcpy(&high, profile + 0x5c, 4); memcpy(&low, profile + 0x60, 4);
        memcpy(&npc_distance_profile, profile + 0xb8, 4); memcpy(&npc_per_frame_profile, profile + 0xbc, 4);
    }
    float live_high, live_low, live_distance;
    int32_t live_per_frame; uintptr_t instance;
    memcpy(&live_high, (void *)(perf + 0x5c), 4); memcpy(&live_low, (void *)(perf + 0x60), 4);
    memcpy(&live_per_frame, (void *)npc_budget, 4); memcpy(&live_distance, (void *)(npc_budget + 4), 4);
    memcpy(&instance, (void *)npc_instance, sizeof(instance));
    l_info("RIO_VITA_PROFILE_LIVE profile_high=%d live_high=%d profile_low=%d live_low=%d "
        "npc_manager=%d npc_active=%u skippable_test=%u profile_npc_per_frame=%d live_npc_per_frame=%d "
        "profile_npc_distance=%d live_npc_distance=%d",
        (int)high, (int)live_high, (int)low, (int)live_low, instance != 0,
        *(unsigned char *)npc_active, *(unsigned char *)(npc_budget - 1),
        (int)npc_per_frame_profile, (int)live_per_frame, (int)npc_distance_profile, (int)live_distance);
}
#endif

#ifdef GANGSTAR_LOD_REPORT
#include <so_util/so_util.h>
#include <stdio.h>
#include <string.h>
extern so_module so_mod;
/* One-off diagnostic (GANGSTAR_LOD_REPORT): the phone profiles, the LOD
 * overrides each carries, and the object LOD table the engine ended up with.
 * Layout from the 1.2.1g library:
 *  - gPerfProfiles: vector<Structs::PerfProfile> (0x124 bytes each); strings at
 *    +0x50 and +0xc4; vector<ALodOverride> at +0x78 (OverrideLodDesc's argument).
 *  - ALodOverride (28 bytes): string name, vector<float>, vector<float>.
 *  - GameObjectManager::sGom: the manager object itself (244 bytes, not a
 *    pointer); vector<LodDesc> at +0xb4 (live) and
 *    +0xc0 (as loaded, before overrides). LodDesc (96 bytes): bool, vector<float>
 *    at +4, string name at +16, vector<float> at +20 and +32.
 * Logged with l_warn so release builds keep it. */
static int lod_ptr_ok(uintptr_t p) { return p >= 0x81000000u && p < 0xa0000000u && !(p & 3); }
static const char *lod_str(uintptr_t field) {
    static char out[4][72]; static unsigned turn;
    char *o = out[turn++ & 3]; o[0] = 0;
    uintptr_t s; memcpy(&s, (void *)field, 4);
    if (!s) return "(null)";
    if (s < 0x81000000u || s >= 0xa0000000u) return "(bad)";
    int32_t length; memcpy(&length, (void *)(s - 12), 4);
    if (length < 0 || length > 64) return "(bad-length)";
    memcpy(o, (void *)s, (size_t)length); o[length] = 0;
    return o;
}
static void lod_floats(char *out, size_t size, uintptr_t vector) {
    uintptr_t b, e; memcpy(&b, (void *)vector, 4); memcpy(&e, (void *)(vector + 4), 4);
    int n = 0; out[0] = 0;
    if (!b || e < b || !lod_ptr_ok(b) || (e - b) > 64 * 4) { snprintf(out, size, "[?]"); return; }
    n += snprintf(out + n, size - (size_t)n, "[");
    for (uintptr_t p = b; p < e && n < (int)size - 16; p += 4) { float f; memcpy(&f, (void *)p, 4); n += snprintf(out + n, size - (size_t)n, "%s%.1f", p == b ? "" : " ", (double)f); }
    snprintf(out + n, size - (size_t)n, "]");
}
static void lod_overrides(uintptr_t profile) {
    uintptr_t b, e; memcpy(&b, (void *)(profile + 0x78), 4); memcpy(&e, (void *)(profile + 0x7c), 4);
    if (!b || e < b || (e - b) % 28 || !lod_ptr_ok(b)) { if (b != e) l_warn("RIO_LOD   overrides=?"); return; }
    for (uintptr_t o = b; o < e; o += 28) {
        char a[256], c[256]; lod_floats(a, sizeof(a), o + 4); lod_floats(c, sizeof(c), o + 16);
        l_warn("RIO_LOD   override %s a=%s b=%s", lod_str(o), a, c);
    }
}
static void lod_table(const char *which, uintptr_t vector) {
    uintptr_t b, e; memcpy(&b, (void *)vector, 4); memcpy(&e, (void *)(vector + 4), 4);
    if (!b || e < b || (e - b) % 96 || !lod_ptr_ok(b)) { l_warn("RIO_LOD %s table=?", which); return; }
    l_warn("RIO_LOD %s entries=%u", which, (unsigned)((e - b) / 96));
    for (uintptr_t d = b; d < e; d += 96) {
        char x[256], y[256], z[256];
        lod_floats(x, sizeof(x), d + 4); lod_floats(y, sizeof(y), d + 20); lod_floats(z, sizeof(z), d + 32);
        l_warn("RIO_LOD %s %s flag=%u v4=%s v20=%s v32=%s", which, lod_str(d + 16), *(unsigned char *)d, x, y, z);
    }
}
void gangstar_lod_report(unsigned frame) {
    static int done;
    if (done || frame < 900 || frame % 300) return;
    uintptr_t profiles = so_symbol(&so_mod, "gPerfProfiles"), phone = so_symbol(&so_mod, "gPhonePerf");
    uintptr_t gom_symbol = so_symbol(&so_mod, "_ZN17GameObjectManager4sGomE");
    if (!profiles || !phone || !gom_symbol) { l_warn("RIO_LOD unavailable"); done = 1; return; }
    uintptr_t gom = gom_symbol, table; memcpy(&table, (void *)(gom + 0xb4), 4);
    if (!lod_ptr_ok(table)) return;   // LOD table not loaded yet (menu): try again later
    done = 1;
    uintptr_t selected; memcpy(&selected, (void *)phone, 4);
    uintptr_t b, e; memcpy(&b, (void *)profiles, 4); memcpy(&e, (void *)(profiles + 4), 4);
    l_warn("RIO_LOD frame=%u selected=%x profiles=%u", frame, (unsigned)selected,
        lod_ptr_ok(b) && e >= b ? (unsigned)((e - b) / 0x124) : 0);
    if (lod_ptr_ok(selected)) {
        l_warn("RIO_LOD selected name=%s other=%s far_high=%d far_low=%d", lod_str(selected + 0x50), lod_str(selected + 0xc4),
            *(int32_t *)(selected + 0x5c), *(int32_t *)(selected + 0x60));
        lod_overrides(selected);
    }
    lod_table("live", gom + 0xb4);
    lod_table("loaded", gom + 0xc0);
}
#endif
