#include "gangstar_vita_profile.h"
#include <assert.h>
#include <stdio.h>

static void put(unsigned char *p, unsigned offset, int32_t v) { memcpy(p + offset, &v, 4); }
static int32_t get(const unsigned char *p, unsigned offset) { int32_t v; memcpy(&v, p + offset, 4); return v; }
static size_t index_of(const char *key) {
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) if (!strcmp(rio_profile_fields[i].key, key)) return i;
    assert(!"unknown key"); return 0;
}
/* Stock DefaultProfile values decoded from PhonePerformanceProfiles.gmap. */
static void stock(unsigned char *p) {
    memset(p, 0xa5, RIO_PROFILE_SIZE);
    put(p, 0x5c, 13000); put(p, 0x60, 60000);
    put(p, 0x8c, 9); put(p, 0x90, 5); put(p, 0x94, 4); put(p, 0x98, 3);
    put(p, 0xb8, 10); put(p, 0xbc, 4);
    put(p, 0x114, 60); put(p, 0x4c, 40);   // despawn radii: placeholders inside the guard range
}
static void parse(RioProfileSettings *s, const char *text) { rio_profile_parse(s, text, strlen(text)); }

int main(void) {
    unsigned char p[RIO_PROFILE_SIZE], reference[RIO_PROFILE_SIZE];
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) {
        const RioProfileField *f = &rio_profile_fields[i];
        assert(f->offset % 4 == 0 && f->offset + 4 <= RIO_PROFILE_SIZE && f->min <= f->max);
        assert(f->vita == RIO_PROFILE_KEEP || (f->vita >= f->min && f->vita <= f->max));
    }

    /* Built-in defaults change nothing; the readback reports the stock values. */
    RioProfileSettings s; rio_profile_defaults(&s);
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) assert(s.value[i] == RIO_PROFILE_KEEP);
    stock(p); memcpy(reference, p, sizeof(p));
    int before[RIO_PROFILE_FIELD_COUNT], after[RIO_PROFILE_FIELD_COUNT];
    assert(rio_profile_apply(p, &s, before, after) == 0 && !memcmp(p, reference, sizeof(p)));
    assert(before[index_of("farPlaneHighResDist")] == 13000 && after[index_of("farPlaneHighResDist")] == 13000);

    /* Reduced values: only those fields change, nothing else is
       touched, and applying again is idempotent. */
    parse(&s, "farPlaneHighResDist=11000\nnpcFullAnimationDistance=8\nnpcAnimationsPerFrame=2\n");
    assert(!s.errors && rio_profile_apply(p, &s, NULL, NULL) == 3);
    assert(get(p, 0x5c) == 11000 && get(p, 0xb8) == 8 && get(p, 0xbc) == 2);
    assert(get(p, 0x60) == 60000 && get(p, 0x90) == 5 && get(p, 0x98) == 3);
    for (unsigned o = 0; o < RIO_PROFILE_SIZE; ++o)
        if (o < 0x5c || (o >= 0x60 && o < 0xb8) || o >= 0xc0) assert(p[o] == reference[o]);
    assert(rio_profile_apply(p, &s, NULL, NULL) == 0);

    /* A file can tune, clamp, keep stock values, and survive junk lines. */
    rio_profile_defaults(&s);
    parse(&s, "# tuning\r\n  maxSpawnCivilians = 3  # fewer peds\n"
              "farPlaneHighResDist=stock\nnpcAnimationsPerFrame=0\nfarPlaneLowResDist=999999999\n"
              "bogus=4\nmaxSpawnVehicles=x\nnoequals\nmaxSpawn=-5\n\n");
    assert(s.errors == 3 && s.enabled == 1);
    stock(p);
    assert(rio_profile_apply(p, &s, NULL, NULL) == 4);
    assert(get(p, 0x90) == 3 && get(p, 0x5c) == 13000 && get(p, 0xbc) == 1);
    assert(get(p, 0x60) == 200000 && get(p, 0x98) == 3 && get(p, 0x8c) == 1 && get(p, 0xb8) == 10);

    /* enabled=0 restores the stock game behaviour regardless of other lines. */
    rio_profile_defaults(&s); parse(&s, "maxSpawn=2\nenabled=0\n");
    stock(p); memcpy(reference, p, sizeof(p));
    assert(rio_profile_apply(p, &s, NULL, after) == 0 && !memcmp(p, reference, sizeof(p)));
    assert(after[index_of("maxSpawn")] == 9);
    rio_profile_defaults(&s); parse(&s, "enabled=2\nenabled=\n"); assert(s.errors == 2 && s.enabled == 1);

    /* An unexpected layout writes nothing. */
    rio_profile_defaults(&s); stock(p); put(p, 0xbc, 100000); memcpy(reference, p, sizeof(p));
    assert(rio_profile_apply(p, &s, NULL, NULL) == -1 && !memcmp(p, reference, sizeof(p)));

    /* Truncated input (no final newline, embedded NUL-free slice). */
    rio_profile_defaults(&s); parse(&s, "npcFullAnimationDistance=12"); assert(!s.errors);
    stock(p); rio_profile_apply(p, &s, NULL, NULL); assert(get(p, 0xb8) == 12);
    /* The shipped example documents exactly the built-in defaults. */
    FILE *example = fopen("extras/perf.cfg.example", "rb");
    assert(example);
    char text[4096]; size_t n = fread(text, 1, sizeof(text), example); fclose(example);
    RioProfileSettings parsed, defaults; rio_profile_defaults(&parsed); rio_profile_defaults(&defaults);
    rio_profile_parse(&parsed, text, n);
    assert(n < sizeof(text) && !parsed.errors && parsed.enabled);
    for (size_t i = 0; i < RIO_PROFILE_FIELD_COUNT; ++i) assert(parsed.value[i] == defaults.value[i]);
    {   // LOD override distance percentage: default, parse, clamp, stock, bad value, scaling and range guard.
        RioProfileSettings l; rio_profile_defaults(&l);
        assert(l.lod_percent == 100);
        const char *a = "lodDistancePercent = 125\n";
        rio_profile_parse(&l, a, strlen(a)); assert(l.lod_percent == 125 && !l.errors);
        const char *b = "lodDistancePercent=4000\n"; rio_profile_parse(&l, b, strlen(b)); assert(l.lod_percent == RIO_PROFILE_LOD_MAX);
        const char *b4 = "lodDistancePercent=400\n"; rio_profile_parse(&l, b4, strlen(b4)); assert(l.lod_percent == 400);
        const char *c = "lodDistancePercent=10\n"; rio_profile_parse(&l, c, strlen(c)); assert(l.lod_percent == RIO_PROFILE_LOD_MIN);
        const char *d = "lodDistancePercent=stock\n"; rio_profile_parse(&l, d, strlen(d)); assert(l.lod_percent == 100);
        const char *e = "lodDistancePercent=far\n"; rio_profile_parse(&l, e, strlen(e)); assert(l.lod_percent == 100 && l.errors == 1);
        {   // An optional field with an implausible stock value is skipped, the rest still apply.
            unsigned char q[RIO_PROFILE_SIZE]; stock(q); put(q, 0x114, -7);
            RioProfileSettings o; rio_profile_defaults(&o);
            const char *t = "vehicleDespawnRadius=200\nfarPlaneHighResDist=11000\n"; rio_profile_parse(&o, t, strlen(t));
            assert(rio_profile_apply(q, &o, NULL, NULL) == 1 && get(q, 0x114) == -7 && get(q, 0x5c) == 11000);
        }
        const char *tp = "lodTablePercent=250\n"; rio_profile_parse(&l, tp, strlen(tp));
        assert(l.lod_table_percent == 250 && l.lod_percent == 100 && l.errors == 1);
        // Whole-table scaling: static entries only.
        assert(rio_profile_lod_table_entry("t1") && rio_profile_lod_table_entry("f0") &&
               rio_profile_lod_table_entry("b1") && rio_profile_lod_table_entry("default"));
        assert(!rio_profile_lod_table_entry("char0") && !rio_profile_lod_table_entry("car0") &&
               !rio_profile_lod_table_entry("vehicle1") && !rio_profile_lod_table_entry("train0") &&
               !rio_profile_lod_table_entry("none") && !rio_profile_lod_table_entry("") && !rio_profile_lod_table_entry(NULL));
        {   // Streaming radii: parse, scale both together, and leave implausible values alone.
            RioProfileSettings r; rio_profile_defaults(&r); assert(r.streaming_percent == 100);
            const char *sp = "streamingRadiusPercent=150\n"; rio_profile_parse(&r, sp, strlen(sp)); assert(r.streaming_percent == 150 && !r.errors);
            unsigned char q[RIO_PROFILE_SIZE]; stock(q); put(q, 0xd4, 4000); put(q, 0xe4, 6000);
            int32_t a, k;
            assert(rio_profile_scale_streaming(q, 150, &a, &k) && a == 4000 && k == 6000 && get(q, 0xd4) == 6000 && get(q, 0xe4) == 9000);
            put(q, 0xd4, 0);
            assert(!rio_profile_scale_streaming(q, 150, &a, &k) && get(q, 0xd4) == 0 && get(q, 0xe4) == 9000);
        }
        float v[3] = {80.0f, 60.0f, 0.0f};
        assert(rio_profile_scale_lod(v, 3, 150) && v[0] == 120.0f && v[1] == 90.0f && v[2] == 0.0f);
        float bad[2] = {110.0f, 5000.0f};
        assert(!rio_profile_scale_lod(bad, 2, 150) && bad[0] == 110.0f && bad[1] == 5000.0f);
    }
    puts("Vita performance profile: LOD override percentage, stock defaults, tested values, idempotence, tuning file, clamping, stock/disable, layout guard and example file passed");
}
