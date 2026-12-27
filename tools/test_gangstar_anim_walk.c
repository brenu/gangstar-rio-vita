// The animation walk against a transcription of the engine's loop, on random trees that change while walked.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NODES 60u
#define SIZE 320u
static uint32_t memory[2][(NODES + 1) * SIZE / 4]; static unsigned side;
static uint32_t log_[2][4096]; static unsigned logged[2];
static uint32_t aw_load(uint32_t at) { assert(at >= SIZE && at < sizeof(memory[0]) && !(at & 3)); return memory[side][at / 4]; }
static void aw_store(uint32_t at, uint32_t v) { assert(at >= SIZE && at < sizeof(memory[0]) && !(at & 3)); memory[side][at / 4] = v; }
static void aw_fetch(uint32_t at) { (void)at; }
static uint32_t mix(uint32_t x) { x ^= x >> 16; x *= 0x45d9f3bu; x ^= x >> 16; x *= 0x45d9f3bu; return x ^ x >> 16; }
static uint32_t salt;
static void note(uint32_t v) { assert(logged[side] < 4096); log_[side][logged[side]++] = v; }
static void detach(uint32_t n) { const uint32_t a = aw_load(n + 4), b = aw_load(n + 8); aw_store(b, a); aw_store(a + 4, b); }
static void attach(uint32_t n, uint32_t p) {
    const uint32_t l = p + 220, last = aw_load(l + 4);
    aw_store(n + 216, p); aw_store(n + 4, l); aw_store(n + 8, last); aw_store(last, n + 4); aw_store(l + 4, n + 4);
}
static void aw_animate(uint32_t n) {
    note(n); const uint32_t h = mix(n * 31 + salt);
    if (h % 5 == 0) aw_store(n + 248, aw_load(n + 248) ^ 0x100);
    if (h % 7 == 0) {                                   // a call that removes this node's first child, or adds one back
        const uint32_t c = aw_load(n + 220);
        if (c != n + 220) { detach(c - 4); aw_store(c - 4 + 216, 0); note(c); }
    }
}
static uint32_t aw_update(uint32_t n) { note(n | 1); return (aw_load(n + 248) & 0x100) || mix(n + salt * 7) % 4 == 0 ? 7 : 0; }
#include "../source/gangstar_anim_walk.h"
static uint32_t engine(uint32_t r5, uint32_t r8) {      // 0x67a47c to 0x67a504
    uint32_t r4 = r8, r6, r7 = aw_load(r5), sl = 0, r3;
a4c8: ++sl; r6 = r5 - 4; r3 = aw_load(r6 + 248);
    if (!(r3 & 0x2000)) goto a538;
    if ((r3 & 24) == 24) goto a538;
    r5 = aw_load(r5);
a4f4: if (r7 == r5) goto a58c;
a4fc: if (r8 != r4) goto a4c8;
    return sl;
a538: aw_animate(r6);
    if (aw_update(r6)) aw_store(r6 + 248, aw_load(r6 + 248) | 256);
    r4 = r5 - 4; r5 = aw_load(r4 + 220); r7 = r4 + 220;
    goto a4f4;
a58c: if (r8 == r4) return sl;
a594: r5 = aw_load(r4 + 4); r6 = aw_load(r4 + 216); r7 = r6 + 220;
    aw_store(r4 + 248, aw_load(r4 + 248) & ~256u);
    if (r7 != r5) { r4 = r6; goto a4fc; }
    { const int same = r8 == r6; r4 = r6; if (!same) goto a594; }
    return sl;
}
int main(void) {
    static uint32_t order[AW_ORDER_MAX]; unsigned known = 0; unsigned long visits = 0;
    for (unsigned round = 0; round < 100000; ++round) {
        salt = (uint32_t)rand(); side = 0; memset(memory, 0, sizeof(memory));
        const unsigned nodes = 2 + (unsigned)rand() % (NODES - 1);
        for (unsigned i = 1; i <= nodes; ++i) {
            const uint32_t n = i * SIZE; aw_store(n + 220, n + 220); aw_store(n + 224, n + 220);
            aw_store(n + 248, (uint32_t)(rand() & 0x3118) | (rand() % 8 ? 24 : 0));
            if (i > 1) attach(n, (i < 4 ? 1 : 2 + (unsigned)rand() % (i - 2)) * SIZE);   // most below node 2
        }
        const unsigned start = rand() % 4 ? 2 : 2 + (unsigned)rand() % (nodes - 1);   // node 1 is its ancestor
        const uint32_t root = start * SIZE;
        memcpy(memory[1], memory[0], sizeof(memory[0])); logged[0] = logged[1] = 0;
        const uint32_t end = aw_load(root + 216);
        const uint32_t a = engine(root + 4, end); side = 1;
        const uint32_t b = aw_walk(root + 4, end, order, &known);
        assert(a == b && logged[0] == logged[1] && !memcmp(log_[0], log_[1], logged[0] * 4) && !memcmp(memory[0], memory[1], sizeof(memory[0])));
        visits += a;
    }
    assert(visits > 500000);
    printf("animation walk: %lu visits agree\n", visits); return 0;
}
