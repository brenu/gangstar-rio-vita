#define _GNU_SOURCE
#include <sys/mman.h>
// Fork-join and split skinning: every piece runs once, the caller never returns
// early, and split output is byte-identical to a single run.
#include "../source/gangstar_fork.h"
#include "../source/gangstar_skin_neon.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define PIECE 48u
static _Atomic unsigned hits[600];
static void count(const void *context, unsigned piece) { assert(*(const unsigned *)context > piece); atomic_fetch_add(&hits[piece], 1); }
static void slice(const void *context, unsigned piece) {
    const RioSkinJob *j = context; unsigned first = piece * PIECE, left = j->verts - first;
    gangstar_skin_slice(j, first, left < PIECE ? left : PIECE);
}
int main(void) {
    assert(gangstar_fork_start());
    for (unsigned round = 0; round < 60000; ++round) {
        unsigned n = 1 + round % 23;   // reused stack slot: a late helper would trip the assert or a count
        gangstar_fork_run(count, &n, n);
        for (unsigned i = 0; i < n; ++i) assert(atomic_exchange(&hits[i], 0) == 1);
    }
    unsigned mine, helped; gangstar_fork_counts(&mine, &helped); assert(helped > 0);

    // Splittability rules.
    static uint8_t in[4096], out[4096], rec[4096];
    RioSkinJob j = {.verts = 40, .rec = rec + 4, .rec_stride = 20, .streams = 2,
        .src = {in, in + 12}, .src_stride = {24, 24}, .dst = {out, out + 12}, .dst_stride = {24, 24}};
    assert(gangstar_skin_splittable(&j));
    j.dst[1] = out + 8; assert(gangstar_skin_splittable(&j));       // overlap inside one vertex is ordered by it
    j.dst[1] = out + 16; assert(!gangstar_skin_splittable(&j));     // spills into the next vertex
    j.dst[1] = out + 12; j.dst_stride[1] = 28; assert(!gangstar_skin_splittable(&j));
    j.dst_stride[1] = 24; j.src[0] = out; assert(!gangstar_skin_splittable(&j));   // in place
    j.src[0] = out + 24 * 40; assert(gangstar_skin_splittable(&j));
    j.rec = out + 100; assert(!gangstar_skin_splittable(&j));
    static float bones[17 * 16]; static uint8_t whole[64 * 1000], split[64 * 1000];
    static uint8_t source[48 * 1000], records[20 * 1000];
    // The engine keeps this address in 32 bits.
    uint8_t *info = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    assert(info != MAP_FAILED);
    uint32_t seed = 9;
#define RND() (seed = seed * 1664525u + 1013904223u, seed >> 8)
    for (unsigned i = 0; i < 17 * 16; ++i) bones[i] = (float)(int)(RND() % 2000) * 0.01f - 10.0f;
    uintptr_t holder = (uintptr_t)bones, slot = (uintptr_t)&holder;
    uint32_t owner[2] = {0, (uint32_t)(uintptr_t)info};
    unsigned forked = 0;
    for (unsigned round = 0; round < 3000; ++round) {
        unsigned verts = 1 + RND() % 1000; info[112] = (uint8_t)(1 + round % 4);
        for (unsigned i = 0; i < sizeof(source) / 4; i += 1 + round % 7) { float f = (float)(int)(RND() % 4000) * 0.003f - 6.0f; memcpy(source + 4 * i, &f, 4); }
        for (unsigned v = 0; v < 1000; ++v) for (unsigned k = 0; k < 4; ++k) {
            records[20 * v + k] = RND() % 16; float w = RND() % 4 ? (float)(RND() % 100) * 0.01f : 0; memcpy(records + 20 * v + 4 + 4 * k, &w, 4); }
        RioSkinJob job = {.verts = verts, .rec = records + 4, .rec_stride = 20, .owner = (uint8_t *)owner, .matrix_slot = (uintptr_t)&slot,
            .streams = round % 3 == 0 ? 1 : round % 3 == 1 ? 2 : 4};
        for (unsigned s = 0; s < 4; ++s) { job.src[s] = source + 12 * s; job.src_stride[s] = 48; job.dst[s] = whole + 12 * s; job.dst_stride[s] = 64; }
        memset(whole, 0x5a, sizeof(whole)); memset(split, 0x5a, sizeof(split));
        gangstar_skin_reference(&job);
        for (unsigned s = 0; s < 4; ++s) job.dst[s] = split + 12 * s;
        assert(gangstar_skin_splittable(&job));
        gangstar_fork_run(slice, &job, (verts + PIECE - 1) / PIECE); ++forked;
        assert(!memcmp(whole, split, sizeof(whole)));
    }
    printf("Split skinning: 60000 fork-joins, %u meshes identical to the engine's order\n", forked);
    return 0;
}
