#ifndef GANGSTAR_VITA_PROFILE_H
#define GANGSTAR_VITA_PROFILE_H
/* Vita overrides for the game's own phone performance profile (gPhonePerf).
 *
 * The Vita matches none of the 29 profiles in the patch OBB's
 * _packRes/PhonePerformanceProfiles.gmap, so the game runs DefaultProfile.
 * DefaultProfile is already a low tier (no post effects, no HD shaders), but
 * the Vita's 444 MHz Cortex-A9 is slower per core than the weakest phones the
 * table was tuned for.
 *
 * Built-in defaults change nothing; perf.cfg can override any field below.
 *
 * Every field below is read live by the engine from the selected profile, so
 * changing it once, right after profile selection, is enough. Offsets are from
 * Structs::PerfProfile::Read in the supplied 1.2.1g library (element size
 * 0x124); the engine's own PerfTweak/RoundRobinTweaks debug menus register the
 * same addresses under the names used here.
 *
 * Portable, allocation-free and host-testable: no Vita headers. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>

#define RIO_PROFILE_SIZE 0x124u
#define RIO_PROFILE_KEEP INT_MIN

typedef struct {
    const char *key;
    unsigned offset;       /* int32 field inside Structs::PerfProfile */
    int min, max;          /* plausible stock range and accepted override range */
    int vita;              /* built-in override, or RIO_PROFILE_KEEP (all are KEEP) */
    int optional;          /* stock value outside min..max: leave this field alone instead
                              of treating the whole layout as unverified */
} RioProfileField;

/* Stock DefaultProfile values are in the comments. */
static const RioProfileField rio_profile_fields[] = {
    /* High-resolution city draw/stream distance. 11000 is Gameloft's own value
       for every "Low" profile (MedScrLow1-3, Scr540Low, SmallScr, ...). The
       low-resolution city still draws out to farPlaneLowResDist. Stock 13000. */
    {"farPlaneHighResDist",      0x5c, 2000, 100000, RIO_PROFILE_KEEP, 0},
    /* Low-resolution city distance. Stock 60000 in every profile. */
    {"farPlaneLowResDist",       0x60, 5000, 200000, RIO_PROFILE_KEEP, 0},
    /* Ambient population. Stock 9 / 5 / 4 / 3 (all profiles use these). */
    {"maxSpawn",                 0x8c, 1, 100, RIO_PROFILE_KEEP, 0},
    {"maxSpawnCivilians",        0x90, 1, 100, RIO_PROFILE_KEEP, 0},
    {"maxSpawnParkedVehicles",   0x94, 1, 100, RIO_PROFILE_KEEP, 0},
    {"maxSpawnVehicles",         0x98, 1, 100, RIO_PROFILE_KEEP, 0},
    /* NPCRoundRobinManager: NPCs nearer than this (metres) animate every frame;
       farther ones with a skippable animation share a per-frame budget.
       Stock 10 m and 4 per frame in every profile. */
    {"npcFullAnimationDistance", 0xb8, 0, 100, RIO_PROFILE_KEEP, 0},
    {"npcAnimationsPerFrame",    0xbc, 1, 64, RIO_PROFILE_KEEP, 0},
    /* Distances past which the spawner removes traffic and pedestrians, as
       registered by the engine's PerfTweak menu. Stock values not yet read
       from the gmap; the wide range only guards against a different layout. */
    {"vehicleDespawnRadius",     0x114, 0, 100000, RIO_PROFILE_KEEP, 1},
    {"civilianDespawnRadius",    0x4c, 0, 100000, RIO_PROFILE_KEEP, 1},
};
#define RIO_PROFILE_FIELD_COUNT (sizeof(rio_profile_fields) / sizeof(rio_profile_fields[0]))

/* LOD override distances (perf.cfg "lodDistancePercent"). The selected
 * profile carries a list of per-category LOD overrides (+0x78, read by
 * GameObjectManager::LoadLodDesc -> OverrideLodDesc when the world loads):
 * entries named t0, b0, p0, p1, p2, each two lists of distances. On the Vita's
 * DefaultProfile they are 110 / 80,60 / 60; the game's highest profiles use
 * 120-130 for all of them. The percentage scales every distance; 100 keeps them. */
#define RIO_PROFILE_LOD_MIN 50
#define RIO_PROFILE_LOD_MAX 1000

typedef struct {
    int enabled;
    int value[RIO_PROFILE_FIELD_COUNT];  /* RIO_PROFILE_KEEP leaves the stock value */
    int lod_percent;                     /* 100: LOD override distances unchanged */
    int lod_table_percent;               /* 100: the rest of the LOD table unchanged */
    int streaming_percent;               /* 100: world streaming radii unchanged */
    unsigned errors;                     /* malformed or unknown lines */
} RioProfileSettings;

/* Scales one list of LOD distances. Returns 0, leaving them alone, if any value
 * is outside the plausible stock range (0-1000, not NaN). */
static inline int rio_profile_scale_lod(float *values, unsigned count, int percent) {
    for (unsigned i = 0; i < count; ++i)
        if (!(values[i] >= 0.0f && values[i] <= 1000.0f)) return 0;
    for (unsigned i = 0; i < count; ++i) values[i] = values[i] * (float)percent / 100.0f;
    return 1;
}

/* The object LOD table (perf.cfg "lodTablePercent"): GameObjectManager's
 * vector<LodDesc> (+0xb4, 96-byte entries; name string at +16, distance lists
 * at +20 and +32), loaded with the world. On the Vita it holds 15 entries and
 * the profile overrides only 5; the rest keep their short stock distances
 * (t1 60, f0 30-70, b1 30-50, default 10-30). The percentage scales the
 * entries the profile does not override, except people, vehicles and the train,
 * whose distances go with the spawner. */
static inline int rio_profile_lod_table_entry(const char *name) {
    static const char *const moving[] = {"char", "car", "vehicle", "train", "none"};
    if (!name || !*name) return 0;
    for (unsigned i = 0; i < sizeof(moving) / sizeof(moving[0]); ++i)
        if (!strncmp(name, moving[i], strlen(moving[i]))) return 0;
    return 1;
}

/* World streaming radii (perf.cfg "streamingRadiusPercent"). WorldPart::
 * LoadGraphicalMap hands the profile's ints at +0xd4 and +0xe4 to the world
 * grid as CRegularGridStreaming::setRadiusAdd (cells load inside it) and
 * setRadiusSafe (cells stay loaded inside it), and GS3DStuff passes the same
 * two to World::UpdateStreaming every frame. Both scale together so the
 * keep radius stays outside the load radius. Returns 0, changing nothing, if
 * either stock value is implausible. */
#define RIO_PROFILE_STREAM_ADD  0xd4
#define RIO_PROFILE_STREAM_SAFE 0xe4
static inline int rio_profile_scale_streaming(unsigned char *profile, int percent, int32_t *add, int32_t *safe) {
    int32_t a, k; memcpy(&a, profile + RIO_PROFILE_STREAM_ADD, 4); memcpy(&k, profile + RIO_PROFILE_STREAM_SAFE, 4);
    if (add) *add = a;
    if (safe) *safe = k;
    if (a < 100 || a > 1000000 || k < 100 || k > 1000000) return 0;
    a = (int32_t)((int64_t)a * percent / 100); k = (int32_t)((int64_t)k * percent / 100);
    memcpy(profile + RIO_PROFILE_STREAM_ADD, &a, 4); memcpy(profile + RIO_PROFILE_STREAM_SAFE, &k, 4);
    return 1;
}

static inline void rio_profile_defaults(RioProfileSettings *s) {
    s->enabled = 1; s->errors = 0; s->lod_percent = 100; s->lod_table_percent = 100; s->streaming_percent = 100;
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) s->value[i] = rio_profile_fields[i].vita;
}

static inline int rio_profile_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

/* Parses an optional key=value file over the defaults. '#' starts a comment.
 * A value of "stock" keeps the game's own value; "enabled=0" disables every
 * override. Out-of-range numbers are clamped; anything else counts as an error
 * and leaves that setting unchanged. */
static inline void rio_profile_parse(RioProfileSettings *s, const char *text, size_t length) {
    size_t at = 0;
    while (at < length) {
        size_t end = at;
        while (end < length && text[end] != '\n') ++end;
        size_t a = at, b = end;
        for (size_t i = a; i < b; ++i) if (text[i] == '#') { b = i; break; }
        while (a < b && rio_profile_space(text[a])) ++a;
        while (b > a && rio_profile_space(text[b - 1])) --b;
        at = end + 1;
        if (a == b) continue;
        size_t eq = a;
        while (eq < b && text[eq] != '=') ++eq;
        if (eq == b) { ++s->errors; continue; }
        size_t ke = eq, vs = eq + 1;
        while (ke > a && rio_profile_space(text[ke - 1])) --ke;
        while (vs < b && rio_profile_space(text[vs])) ++vs;
        size_t key_length = ke - a, value_length = b - vs;
        const char *key = text + a, *value = text + vs;
        int keep = value_length == 5 && !memcmp(value, "stock", 5);
        long number = 0; int valid = value_length > 0 && value_length <= 9;
        size_t p = 0;
        if (valid && value[0] == '-') { if (value_length == 1) valid = 0; p = 1; }
        for (; valid && p < value_length; ++p) {
            if (value[p] < '0' || value[p] > '9') { valid = 0; break; }
            number = number * 10 + (value[p] - '0');
        }
        if (valid && value[0] == '-') number = -number;
        if (key_length == 7 && !memcmp(key, "enabled", 7)) {
            if (valid && (number == 0 || number == 1)) s->enabled = (int)number;
            else ++s->errors;
            continue;
        }
        int *percent = key_length == 18 && !memcmp(key, "lodDistancePercent", 18) ? &s->lod_percent :
            key_length == 15 && !memcmp(key, "lodTablePercent", 15) ? &s->lod_table_percent :
            key_length == 22 && !memcmp(key, "streamingRadiusPercent", 22) ? &s->streaming_percent : NULL;
        if (percent) {
            if (keep) *percent = 100;
            else if (!valid) ++s->errors;
            else *percent = number < RIO_PROFILE_LOD_MIN ? RIO_PROFILE_LOD_MIN :
                number > RIO_PROFILE_LOD_MAX ? RIO_PROFILE_LOD_MAX : (int)number;
            continue;
        }
        size_t field = RIO_PROFILE_FIELD_COUNT;
        for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i)
            if (strlen(rio_profile_fields[i].key) == key_length &&
                !memcmp(rio_profile_fields[i].key, key, key_length)) { field = i; break; }
        if (field == RIO_PROFILE_FIELD_COUNT || (!keep && !valid)) { ++s->errors; continue; }
        if (keep) { s->value[field] = RIO_PROFILE_KEEP; continue; }
        const RioProfileField *f = &rio_profile_fields[field];
        if (number < f->min) number = f->min;
        if (number > f->max) number = f->max;
        s->value[field] = (int)number;
    }
}

/* Writes the selected overrides. Every stock value is range-checked first; if
 * any looks wrong the layout is not the verified one and nothing is written.
 * Returns the number of changed fields, or -1 on a layout mismatch. Optional
 * before[]/after[] receive the stock and resulting values. */
static inline int rio_profile_apply(unsigned char *profile, const RioProfileSettings *s,
    int before[RIO_PROFILE_FIELD_COUNT], int after[RIO_PROFILE_FIELD_COUNT]) {
    int stock[RIO_PROFILE_FIELD_COUNT];
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) {
        const RioProfileField *f = &rio_profile_fields[i];
        int32_t v; memcpy(&v, profile + f->offset, sizeof(v));
        if ((v < f->min || v > f->max) && !f->optional) return -1;
        stock[i] = v;
        if (before) before[i] = v;
    }
    int changed = 0;
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) {
        int32_t v = stock[i];
        const RioProfileField *f = &rio_profile_fields[i];
        int unverified = v < f->min || v > f->max;   // only optional fields get here
        if (s->enabled && !unverified && s->value[i] != RIO_PROFILE_KEEP && s->value[i] != v) {
            v = s->value[i];
            memcpy(profile + rio_profile_fields[i].offset, &v, sizeof(v));
            ++changed;
        }
        if (after) after[i] = v;
    }
    return changed;
}
#endif
