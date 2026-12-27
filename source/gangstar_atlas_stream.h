/* Atlas streaming (GANGSTAR_ATLAS_STREAMING).
 *
 * World atlases (2048x2048 ETC1 DDS chains, 2.8 MB) are created synchronously
 * on the frame thread by CColladaFactory::createImage. The engine has no
 * low-res path for them (only lightmaps stream), and a district burst asks for
 * ~10 MB/s, about the card's read speed, so read-ahead cannot hide it.
 *
 * On a frame-thread open the engine instead gets a placeholder: the file's own
 * 256x256-and-smaller mips (one ~44 KB read from the tail of the entry). A
 * worker reads the full entry; the frame thread then re-uploads the full chain
 * into the same GL texture. Final pixels are the original data.
 *
 * The same path serves the reduced world textures (GANGSTAR_WORLD_TEXTURE_LOD):
 * their target is the entry's own 512x512-and-smaller chain, the texture the
 * port serves today, and the placeholder is its 128x128 tail. On hardware
 * ~260 first-time loads of these, read synchronously, were the largest single
 * cost of the frame drops on a favela-Copacabana drive (30 Nov 2026).
 *
 * The GL texture is identified by content: the first upload of a placeholder's
 * level 0 carries our bytes (a hash of the whole level), and the texture bound
 * at that moment is the one. Some textures have the engine skip their top mip
 * (characters, seen on hardware 28 Nov 2026): then the first upload carries our
 * level 1, and the swap skips the same top level. A glDeleteTextures of that
 * name cancels the swap. */
#ifndef GANGSTAR_ATLAS_STREAM_H
#define GANGSTAR_ATLAS_STREAM_H
#include "gangstar_texture_lod.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define RIO_ATLAS_EDGE 256u
#define RIO_ATLAS_SLOTS 128u            // jobs are small; district bursts open dozens at once
#define RIO_ATLAS_READY_BYTES (6u * 1024u * 1024u)   // loaded buffers waiting for a swap
#define RIO_ATLAS_SWAP_MAX 4u           // swaps per frame ...
#define RIO_ATLAS_SWAP_BYTES (1024u * 1024u)         // ... until this much was uploaded (at least one)
#define RIO_ATLAS_SIGNATURE 32u
#define RIO_ATLAS_FORMAT 0x8d64u        // GL_ETC1_RGB8_OES
#define RIO_ATLAS_UNCLAIMED_US 4000000u // unclaimed: drop the full data, keep the record
#define RIO_ATLAS_PARK_US 120000000u    // a parked record stays claimable this long
#define RIO_ATLAS_TINY_EDGE 64u         // resident placeholders: no storage read on open

// PARKED: placeholder not uploaded yet (the engine may upload lazily). No data
// is held; a later claim queues the full read again.
enum { RIO_ATLAS_FREE, RIO_ATLAS_QUEUED, RIO_ATLAS_READING, RIO_ATLAS_READY, RIO_ATLAS_FAILED, RIO_ATLAS_PARKED,
    // Large chains: another thread fills their graphics memory (COPYING); once
    // STAGED the frame thread only points the texture at it.
    RIO_ATLAS_COPYING, RIO_ATLAS_STAGED };
#define RIO_ATLAS_STAGE_MIN (64u * 1024u)   // smaller chains are uploaded directly

typedef struct {
    int state, cancelled, archive;
    uint32_t offset, size;
    unsigned gl;                        // 0 until the placeholder's upload is seen
    uint64_t born_us, claimed_us;
    unsigned char header[128];          // header of the chain to upload (the full entry, or its reduced target)
    uint32_t read_offset, read_size;    // that chain's bytes within the entry (after the 128-byte header)
    int full;                           // the target is the whole entry (then it may go to the hot cache)
    unsigned char signature[RIO_ATLAS_SIGNATURE];
    uint32_t signature_level_bytes;     // placeholder level-0 size
    uint64_t hash[2];                   // whole placeholder level 0 and level 1
    uint32_t level_bytes[2];
    unsigned drop;                      // top levels the engine skipped (from the claim)
    int lightmap;                       // full lightmap: the worker copies it from the source cache when there
    int swizzled;                       // data levels already in GPU (swizzled) order
    unsigned char *data;                // full entry once READY (owned)
    void *gpu;                          // its graphics memory while COPYING or STAGED (owned)
} RioAtlasJob;

typedef struct {
    RioAtlasJob jobs[RIO_ATLAS_SLOTS];
    unsigned opened, claimed, swapped, cancelled, expired, failed, busy, ineligible, parked, late_claims, unmatched;
    uint64_t claim_wait_max_us;
} RioAtlasTable;

// ETC1 4x4 blocks along one edge (vitaGL's ALIGNBLOCK(n, 4)).
static inline uint32_t rio_atlas_blocks(uint32_t pixels) { return (pixels + 3) / 4; }
// Level geometry of a validated chain (header from rio_lod_plan_edge's rules).
static inline uint32_t rio_atlas_level_bytes(uint32_t width, uint32_t height) {
    return ((width + 3) / 4) * ((height + 3) / 4) * 8;
}

// A placeholder plan for an entry, or 0 when the layout is not the exact
// supported ETC1 chain (those keep the normal path).
static inline int rio_atlas_plan(const unsigned char *header, uint32_t size, RioTextureLod *plan) {
    return rio_lod_plan_edge(header, size, plan, RIO_ATLAS_EDGE);
}

// Free slot, or -1.
static inline int rio_atlas_reserve(RioAtlasTable *t) {
    int oldest = -1;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) {
        RioAtlasJob *j = &t->jobs[i];
        if (j->state == RIO_ATLAS_FREE) return (int)i;
        if (j->state == RIO_ATLAS_PARKED && !j->gl && (oldest < 0 || j->born_us < t->jobs[oldest].born_us)) oldest = (int)i;
    }
    if (oldest >= 0) { t->jobs[oldest] = (RioAtlasJob){0}; ++t->expired; }
    return oldest;
}
static inline uint32_t rio_atlas_job_bytes(const RioAtlasJob *j) { return 128u + j->read_size; }
static inline int rio_atlas_loaded(const RioAtlasJob *j) {
    return j->data && (j->state == RIO_ATLAS_READY || j->state == RIO_ATLAS_COPYING || j->state == RIO_ATLAS_STAGED);
}
static inline size_t rio_atlas_ready_bytes(const RioAtlasTable *t) {
    size_t n = 0;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i)
        if (rio_atlas_loaded(&t->jobs[i])) n += rio_atlas_job_bytes(&t->jobs[i]);
    return n;
}
static inline unsigned rio_atlas_ready_count(const RioAtlasTable *t) {
    unsigned n = 0;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) n += t->jobs[i].state == RIO_ATLAS_READY && t->jobs[i].data;
    return n;
}

// Resident placeholders are tiny, and tiny mips of different textures can be
// identical: a per-open tag in the pixel-index half of the last ETC1 block of
// level 0 and level 1 keeps every claim unique. The swap replaces those levels.
static inline void rio_atlas_tag(unsigned char *placeholder, uint32_t length, uint32_t tag) {
    if (length < 128) return;
    uint32_t width = rio_lod_u32(placeholder + 16), height = rio_lod_u32(placeholder + 12), at = 128;
    for (unsigned level = 0; level < 2; ++level) {
        uint32_t bytes = rio_atlas_level_bytes(width, height);
        if (bytes < 8 || at + bytes > length) return;
        memcpy(placeholder + at + bytes - 4, &tag, 4);
        at += bytes;
        if (width > 1) width >>= 1;
        if (height > 1) height >>= 1;
    }
}

static inline uint64_t rio_atlas_hash(const void *data, uint32_t bytes) {
    const unsigned char *p = data; uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i < bytes; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
// Upload hook: does this level-0 upload carry a pending placeholder? Claims the
// oldest matching unclaimed job for `bound` (a parked one is queued again).
// Returns the slot or -1.
static inline int rio_atlas_claim(RioAtlasTable *t, unsigned level, unsigned format, uint32_t bytes,
    const void *data, unsigned bound, uint64_t now_us) {
    if (level || format != RIO_ATLAS_FORMAT || !data || !bound || bytes < 8) return -1;
    int best = -1; unsigned best_drop = 0; uint64_t hash = 0; int hashed = 0;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) {
        RioAtlasJob *j = &t->jobs[i];
        if (j->state == RIO_ATLAS_FREE || j->gl || j->cancelled) continue;
        for (unsigned drop = 0; drop < 2; ++drop) {
            if (j->level_bytes[drop] != bytes) continue;
            if (!hashed) { hash = rio_atlas_hash(data, bytes); hashed = 1; }
            if (j->hash[drop] != hash) continue;
            if (best < 0 || j->born_us < t->jobs[best].born_us) { best = (int)i; best_drop = drop; }
        }
    }
    if (best >= 0) {
        RioAtlasJob *j = &t->jobs[best];
        j->gl = bound; j->drop = best_drop; j->claimed_us = now_us; ++t->claimed;
        if (now_us - j->born_us > t->claim_wait_max_us) t->claim_wait_max_us = now_us - j->born_us;
        if (j->state == RIO_ATLAS_PARKED) { j->state = RIO_ATLAS_QUEUED; ++t->late_claims; }
    } else if (bytes == rio_atlas_level_bytes(RIO_ATLAS_EDGE, RIO_ATLAS_EDGE)) ++t->unmatched;
    return best;
}

// glDeleteTextures hook: no swap may target a deleted (and reusable) name.
static inline void rio_atlas_forget_names(RioAtlasTable *t, int count, const unsigned *names) {
    for (int n = 0; n < count; ++n) {
        if (!names[n]) continue;
        for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) {
            RioAtlasJob *j = &t->jobs[i];
            if (j->state != RIO_ATLAS_FREE && j->gl == names[n] && !j->cancelled) { j->cancelled = 1; ++t->cancelled; }
        }
    }
}

// Frame step: the slot of a job ready to swap (claimed, loaded, alive; STAGED ones first), or -1.
// Parks unclaimed jobs (dropping their data), retires cancelled, failed and
// long-parked ones. `release` frees a job's data. The worker only touches
// QUEUED/READING jobs and the copier COPYING ones, so those two are left alone here.
static inline int rio_atlas_step(RioAtlasTable *t, uint64_t now_us, void (*release)(RioAtlasJob *)) {
    int ready = -1;
    for (unsigned i = 0; i < RIO_ATLAS_SLOTS; ++i) {
        RioAtlasJob *j = &t->jobs[i];
        if (j->state == RIO_ATLAS_FREE || j->state == RIO_ATLAS_READING || j->state == RIO_ATLAS_COPYING) continue;
        uint64_t age = now_us - j->born_us;
        if (j->state == RIO_ATLAS_FAILED || j->cancelled) {
            if (j->state == RIO_ATLAS_FAILED) ++t->failed;
            release(j); *j = (RioAtlasJob){0}; continue;
        }
        if (j->gl) {
            if (j->state != RIO_ATLAS_READY && j->state != RIO_ATLAS_STAGED) continue;
            const RioAtlasJob *best = ready < 0 ? NULL : &t->jobs[ready];
            const int staged = j->state == RIO_ATLAS_STAGED, best_staged = best && best->state == RIO_ATLAS_STAGED;
            if (!best || staged > best_staged || (staged == best_staged && j->claimed_us < best->claimed_us)) ready = (int)i;
            continue;
        }
        if (j->state == RIO_ATLAS_PARKED) {
            if (age > RIO_ATLAS_PARK_US) { *j = (RioAtlasJob){0}; ++t->expired; }
            continue;
        }
        if (age > RIO_ATLAS_UNCLAIMED_US) { release(j); j->state = RIO_ATLAS_PARKED; ++t->parked; }
    }
    return ready;
}
#endif
