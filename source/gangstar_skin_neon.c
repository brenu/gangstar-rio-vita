/* NEON software skinning (GANGSTAR_NEON_SKIN).
 *
 * Replaces the three per-vertex loops of
 * glitch::collada::detail::CSoftwareSkinTechnique::skin (position only,
 * position + normal, position + normal + two tangent vectors). The engine's
 * loops do every product and sum as a separately rounded single-precision
 * VFP operation; NEON VMUL/VMLA/VADD round the same way, four lanes at once,
 * so the results are bit-identical (denormal inputs aside: NEON flushes them).
 *
 * Per bone j with weight w and matrix m (column-major, 17 floats apart):
 *   position  P = ((y*m4 + x*m0) + m12) + z*m8   (per row: m4/m0/m12/m8 + row)
 *   direction D = (x*m0 + y*m4) + z*m8
 *   acc += w*P (acc starts at +0.0)
 * The loop stops at the bone count or at the first zero weight after the
 * first; a zero first weight or a zero count gives a zero vertex. */
#pragma GCC optimize("no-fast-math")
#include "gangstar_skin_neon.h"
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static inline float ld(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static inline void st(uint8_t *p, float v) { memcpy(p, &v, 4); }
static inline unsigned bone_count(const RioSkinJob *job) {
    uint32_t info; memcpy(&info, job->owner + 4, 4);
    return *(const uint8_t *)((uintptr_t)info + 112);
}
static inline const float *matrices(const RioSkinJob *job) {
    uintptr_t holder = *(const uintptr_t *)job->matrix_slot;
    return *(const float *const *)holder;
}

void gangstar_skin_reference(const RioSkinJob *job) {
    const uint8_t *rec = job->rec;
    const uint8_t *src[4]; uint8_t *dst[4];
    for (unsigned s = 0; s < job->streams; ++s) { src[s] = job->src[s]; dst[s] = job->dst[s]; }
    for (unsigned v = 0; v < job->verts; ++v) {
        unsigned count = bone_count(job);
        const float *mats = matrices(job);
        const uint8_t *index = rec - 4;
        float acc[4][3] = {{0}};
        float in[4][3];
        for (unsigned s = 0; s < job->streams; ++s)
            for (unsigned c = 0; c < 3; ++c) in[s][c] = ld(src[s] + 4 * c);
        if (count && ld(rec) != 0.0f) {
            for (unsigned j = 0; j < count; ++j) {
                float w = ld(rec + 4 * j);
                if (j && w == 0.0f) break;
                const float *m = mats + 17u * index[j];
                for (unsigned r = 0; r < 3; ++r) {
                    volatile float t = in[0][1] * m[4 + r];
                    t = t + in[0][0] * m[r];
                    t = t + m[12 + r];
                    t = t + in[0][2] * m[8 + r];
                    volatile float p = w * t;
                    acc[0][r] = acc[0][r] + p;
                }
                for (unsigned s = 1; s < job->streams; ++s)
                    for (unsigned r = 0; r < 3; ++r) {
                        volatile float t = in[s][0] * m[r];
                        t = t + in[s][1] * m[4 + r];
                        t = t + in[s][2] * m[8 + r];
                        volatile float p = w * t;
                        acc[s][r] = acc[s][r] + p;
                    }
            }
        }
        for (unsigned s = 0; s < job->streams; ++s) {
            for (unsigned c = 0; c < 3; ++c) st(dst[s] + 4 * c, acc[s][c]);
            src[s] += job->src_stride[s]; dst[s] += job->dst_stride[s];
        }
        rec += job->rec_stride;
    }
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
static inline float32x4_t load3(const uint8_t *p) {
    float32x2_t lo = vreinterpret_f32_u8(vld1_u8(p));
    float32x2_t hi = vld1_dup_f32((const float *)(const void *)(p + 8));
    return vcombine_f32(lo, hi);
}
static inline void store3(uint8_t *p, float32x4_t v) {
    vst1_u8(p, vreinterpret_u8_f32(vget_low_f32(v)));
    st(p + 8, vgetq_lane_f32(v, 2));
}
void gangstar_skin_run(const RioSkinJob *job) {
    const uint8_t *rec = job->rec;
    const unsigned streams = job->streams;
    const uint8_t *s0 = job->src[0], *s1 = job->src[1], *s2 = job->src[2], *s3 = job->src[3];
    uint8_t *d0 = job->dst[0], *d1 = job->dst[1], *d2 = job->dst[2], *d3 = job->dst[3];
    const float32x4_t zero = vdupq_n_f32(0.0f);
    for (unsigned v = 0; v < job->verts; ++v) {
        unsigned count = bone_count(job);
        const float *mats = matrices(job);
        const uint8_t *index = rec - 4;
        float32x4_t a0 = zero, a1 = zero, a2 = zero, a3 = zero;
        const float32x4_t p = load3(s0);
        float32x4_t n = zero, t = zero, b = zero;
        if (streams > 1) n = load3(s1);
        if (streams > 2) { t = load3(s2); b = load3(s3); }
        if (count && ld(rec) != 0.0f) {
            for (unsigned j = 0; j < count; ++j) {
                const float w = ld(rec + 4 * j);
                if (j && w == 0.0f) break;
                const float *m = mats + 17u * index[j];
                const float32x4_t c0 = vld1q_f32(m), c1 = vld1q_f32(m + 4), c2 = vld1q_f32(m + 8), c3 = vld1q_f32(m + 12);
                float32x4_t q = vmulq_lane_f32(c1, vget_low_f32(p), 1);
                q = vmlaq_lane_f32(q, c0, vget_low_f32(p), 0);
                q = vaddq_f32(q, c3);
                q = vmlaq_lane_f32(q, c2, vget_high_f32(p), 0);
                a0 = vmlaq_n_f32(a0, q, w);
                if (streams > 1) {
                    float32x4_t r = vmulq_lane_f32(c0, vget_low_f32(n), 0);
                    r = vmlaq_lane_f32(r, c1, vget_low_f32(n), 1);
                    r = vmlaq_lane_f32(r, c2, vget_high_f32(n), 0);
                    a1 = vmlaq_n_f32(a1, r, w);
                    if (streams > 2) {
                        float32x4_t u = vmulq_lane_f32(c0, vget_low_f32(t), 0);
                        u = vmlaq_lane_f32(u, c1, vget_low_f32(t), 1);
                        u = vmlaq_lane_f32(u, c2, vget_high_f32(t), 0);
                        a2 = vmlaq_n_f32(a2, u, w);
                        float32x4_t e = vmulq_lane_f32(c0, vget_low_f32(b), 0);
                        e = vmlaq_lane_f32(e, c1, vget_low_f32(b), 1);
                        e = vmlaq_lane_f32(e, c2, vget_high_f32(b), 0);
                        a3 = vmlaq_n_f32(a3, e, w);
                    }
                }
            }
        }
        store3(d0, a0); s0 += job->src_stride[0]; d0 += job->dst_stride[0];
        if (streams > 1) { store3(d1, a1); s1 += job->src_stride[1]; d1 += job->dst_stride[1]; }
        if (streams > 2) {
            store3(d2, a2); s2 += job->src_stride[2]; d2 += job->dst_stride[2];
            store3(d3, a3); s3 += job->src_stride[3]; d3 += job->dst_stride[3];
        }
        rec += job->rec_stride;
    }
}
#else
void gangstar_skin_run(const RioSkinJob *job) { gangstar_skin_reference(job); }
#endif

/* Runs vertices [first, first + count) of a job. Every vertex reads and writes
 * only its own records, so slices give the same bytes as one full run as long
 * as gangstar_skin_splittable() holds. */
void gangstar_skin_slice(const RioSkinJob *job, unsigned first, unsigned count) {
    RioSkinJob part = *job;
    part.verts = count; part.rec += job->rec_stride * first;
    for (unsigned s = 0; s < job->streams; ++s) {
        part.src[s] += job->src_stride[s] * first;
        part.dst[s] += job->dst_stride[s] * first;
    }
    gangstar_skin_run(&part);
}

/* 1 if no vertex's output can touch another vertex's output or any input:
 * all outputs share one stride, one vertex's outputs fit inside it, and the
 * output range does not meet any input range. */
int gangstar_skin_splittable(const RioSkinJob *job) {
    if (!job->verts || !job->streams) return 0;
    const size_t stride = job->dst_stride[0];
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (unsigned s = 0; s < job->streams; ++s) {
        const uintptr_t d = (uintptr_t)job->dst[s];
        if (job->dst_stride[s] != stride) return 0;
        if (d < lo) lo = d;
        if (d + 12 > hi) hi = d + 12;
    }
    if (hi - lo > stride) return 0;
    hi += stride * (job->verts - 1);
    for (unsigned s = 0; s <= job->streams; ++s) {
        const uintptr_t a = s < job->streams ? (uintptr_t)job->src[s] : (uintptr_t)job->rec - 4;
        const size_t step = s < job->streams ? job->src_stride[s] : job->rec_stride;
        const size_t tail = s < job->streams ? 12 : job->rec_stride;
        if (a < hi && a + step * (job->verts - 1) + tail > lo) return 0;
    }
    return 1;
}

/* Random bones, weights and vertices through both versions; 1 if identical. */
int gangstar_skin_self_test(void) {
    static float bones[17 * 8];
    static uint8_t recs[64 * 24], src[4][64 * 16], out_a[4][64 * 16], out_b[4][64 * 16];
    static uint8_t info[128];
    static uintptr_t holder_value, slot_value;
    uint32_t seed = 0x1234567u;
#define RND() (seed = seed * 1664525u + 1013904223u, seed)
#define RF() ((float)(int32_t)(RND() >> 8) / 1048576.0f)
    for (unsigned i = 0; i < 17 * 8; ++i) bones[i] = RF();
    holder_value = (uintptr_t)bones; slot_value = (uintptr_t)&holder_value;
    uintptr_t info_addr = (uintptr_t)info;
    uint8_t owner[8]; memcpy(owner + 4, &info_addr, 4);
    for (unsigned round = 0; round < 12; ++round) {
        info[112] = (uint8_t)(round % 5);   // 0..4 bones
        const unsigned rec_stride = 4u + 4u * 4u;
        for (unsigned v = 0; v < 64; ++v) {
            uint8_t *r = recs + v * rec_stride;
            for (unsigned k = 0; k < 4; ++k) r[k] = (uint8_t)(RND() % 8);
            for (unsigned k = 0; k < 4; ++k) {
                float w = (RND() % 4) ? RF() : 0.0f;
                memcpy(r + 4 + 4 * k, &w, 4);
            }
        }
        for (unsigned s = 0; s < 4; ++s) for (unsigned i = 0; i < 64 * 4; ++i) { float f = RF(); memcpy(src[s] + 4 * i, &f, 4); }
        RioSkinJob job = {.verts = 64, .rec = recs + 4, .rec_stride = rec_stride, .owner = owner,
            .matrix_slot = (uintptr_t)&slot_value, .streams = (round % 3) == 0 ? 1u : (round % 3) == 1 ? 2u : 4u};
        for (unsigned s = 0; s < 4; ++s) { job.src[s] = src[s]; job.src_stride[s] = 12 + 4 * (s & 1); job.dst_stride[s] = 16; }
        for (unsigned s = 0; s < 4; ++s) job.dst[s] = out_a[s];
        memset(out_a, 0x5a, sizeof(out_a)); memset(out_b, 0x5a, sizeof(out_b));
        gangstar_skin_run(&job);
        for (unsigned s = 0; s < 4; ++s) job.dst[s] = out_b[s];
        gangstar_skin_reference(&job);
        if (memcmp(out_a, out_b, sizeof(out_a))) return 0;
    }
    return 1;
#undef RF
#undef RND
}

#if defined(GANGSTAR_NEON_SKIN) && defined(__vita__)
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
extern so_module so_mod;

#ifdef GANGSTAR_SKIN_SPLIT
#include "gangstar_fork.h"
#define SLICE 48u   // vertices per piece: big enough to outweigh claiming it
static unsigned split_runs;
static void slice_entry(const void *job, unsigned piece) {
    const RioSkinJob *j = job;
    const unsigned first = piece * SLICE, left = j->verts - first;
    gangstar_skin_slice(j, first, left < SLICE ? left : SLICE);
}
static void skin_job(const RioSkinJob *job) {
    if (job->verts < 2 * SLICE || !gangstar_skin_splittable(job)) { gangstar_skin_run(job); return; }
    ++split_runs;
    gangstar_fork_run(slice_entry, job, (job->verts + SLICE - 1) / SLICE);
}
#else
#define skin_job gangstar_skin_run
#endif

// Loop heads (file offsets) and the blocks each loop leaves through.
#define HEAD_ALL 0x7c0278u   // position + normal + two tangent vectors
#define HEAD_PN 0x7c06b8u    // position + normal
#define HEAD_P 0x7c0890u     // position only
#define EXIT_ALL 0x7c09ccu
#define EXIT_PN 0x7c0abcu
#define EXIT_P 0x7c09fcu
static uintptr_t resume[3];   // verify mode: relocated loop heads
static unsigned verify_mode;
static unsigned long long runs[3], vertices[3];
/* Verify mode: the engine's own loop writes the real output; at the loop's
 * exit (before the buffers are unmapped) its bytes are saved, NEON runs into
 * the same memory (so any overlap between streams behaves the same), the two
 * are compared, and the engine's bytes are put back. */
static struct { RioSkinJob job; int pending; } check;
static uint8_t snapshot[256 * 1024];
static unsigned check_jobs, check_vertices, check_mismatch, check_skipped;
static const uint8_t *active_frame; static unsigned active_kind; static uint32_t active_limit, active_next;
static uintptr_t exit_resume[3];

static inline uint32_t f(const uint8_t *frame, unsigned off) { uint32_t v; memcpy(&v, frame + off, 4); return v; }

static void span_of(const uint8_t *base, size_t stride, unsigned n, uintptr_t *lo, uintptr_t *hi) {
    uintptr_t a = (uintptr_t)base, e = a + (uintptr_t)stride * (n - 1) + 12;
    if (a < *lo) *lo = a;
    if (e > *hi) *hi = e;
}

static void verify_pending(void) {
    if (!check.pending) return;
    check.pending = 0;
    active_frame = 0;
    RioSkinJob *j = &check.job;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (unsigned s = 0; s < j->streams; ++s) span_of(j->dst[s], j->dst_stride[s], j->verts, &lo, &hi);
    int overlap = hi - lo > sizeof(snapshot);
    for (unsigned s = 0; s < j->streams && !overlap; ++s) {
        uintptr_t slo = UINTPTR_MAX, shi = 0;
        span_of(j->src[s], j->src_stride[s], j->verts, &slo, &shi);
        if (slo < hi && shi > lo) overlap = 1;   // in-place skinning: can't run twice
    }
    if (overlap) { ++check_skipped; return; }
    memcpy(snapshot, (const void *)lo, hi - lo);
    skin_job(j);
    ++check_jobs; check_vertices += j->verts;
    if (memcmp(snapshot, (const void *)lo, hi - lo)) {
        if (check_mismatch < 16) {
            size_t k = 0; while (((const uint8_t *)lo)[k] == snapshot[k]) ++k;
            k &= ~(size_t)3;
            uint32_t e, n; memcpy(&e, snapshot + k, 4); memcpy(&n, (const uint8_t *)lo + k, 4);
            l_warn("RIO_SKIN_NEON mismatch streams=%u verts=%u byte=%u engine=%08x neon=%08x strides=%u,%u", j->streams, j->verts,
                (unsigned)k, e, n, (unsigned)j->dst_stride[0], (unsigned)j->dst_stride[1]);
        }
        ++check_mismatch;
        memcpy((void *)lo, snapshot, hi - lo);
    }
}
static uint32_t verify_exit(unsigned kind) { verify_pending(); return exit_resume[kind]; }
uint32_t gangstar_skin_exit_all(const uint32_t *r, const uint8_t *frame) { (void)r; (void)frame; return verify_exit(0); }
uint32_t gangstar_skin_exit_pn(const uint32_t *r, const uint8_t *frame) { (void)r; (void)frame; return verify_exit(1); }
uint32_t gangstar_skin_exit_p(const uint32_t *r, const uint8_t *frame) { (void)r; (void)frame; return verify_exit(2); }

// regs: r0..r12, lr as pushed by the thunk; frame: the skin function's sp.
static uint32_t dispatch(unsigned kind, const uint32_t *regs, const uint8_t *frame) {
    RioSkinJob job = {0};
    uint32_t counter, limit = f(frame, 100);
    if (kind == 0) {
        counter = f(frame, 112);
        job.rec = (const uint8_t *)regs[12]; job.owner = (const uint8_t *)f(frame, 148);
        job.matrix_slot = f(frame, 88) + f(frame, 164); job.streams = 4;
        job.src[0] = (const uint8_t *)f(frame, 76); job.src_stride[0] = f(frame, 96);
        job.dst[0] = (uint8_t *)regs[10]; job.dst_stride[0] = f(frame, 92);
        job.src[1] = (const uint8_t *)f(frame, 84); job.src_stride[1] = f(frame, 140);
        job.dst[1] = (uint8_t *)regs[9]; job.dst_stride[1] = f(frame, 144);
        job.src[2] = (const uint8_t *)f(frame, 80); job.src_stride[2] = f(frame, 124);
        job.dst[2] = (uint8_t *)regs[8]; job.dst_stride[2] = f(frame, 128);
        job.src[3] = (const uint8_t *)regs[7]; job.src_stride[3] = f(frame, 132);
        job.dst[3] = (uint8_t *)regs[11]; job.dst_stride[3] = f(frame, 136);
    } else if (kind == 1) {
        counter = f(frame, 8);
        job.rec = (const uint8_t *)regs[6]; job.owner = (const uint8_t *)regs[1];
        job.matrix_slot = f(frame, 88) + f(frame, 24); job.streams = 2;
        job.src[0] = (const uint8_t *)regs[8]; job.src_stride[0] = f(frame, 96);
        job.dst[0] = (uint8_t *)regs[10]; job.dst_stride[0] = f(frame, 92);
        job.src[1] = (const uint8_t *)regs[11]; job.src_stride[1] = f(frame, 12);
        job.dst[1] = (uint8_t *)regs[9]; job.dst_stride[1] = f(frame, 20);
    } else {
        counter = regs[8];
        job.rec = (const uint8_t *)regs[6]; job.owner = (const uint8_t *)regs[5];
        job.matrix_slot = f(frame, 88) + regs[11]; job.streams = 1;
        job.src[0] = (const uint8_t *)regs[9]; job.src_stride[0] = f(frame, 96);
        job.dst[0] = (uint8_t *)regs[10]; job.dst_stride[0] = f(frame, 92);
    }
    job.rec_stride = f(frame, 108);
    job.verts = limit > counter ? limit - counter : 0;
    static const uint32_t exits[3] = {EXIT_ALL, EXIT_PN, EXIT_P};
    if (verify_mode) {
        /* The engine's loop comes back to its (patched) head for every
         * vertex: only the first entry of a run records a check. */
        if (frame == active_frame && kind == active_kind && limit == active_limit && counter == active_next) {
            active_next = counter + 1;
            return resume[kind];
        }
        verify_pending();
        active_frame = frame; active_kind = kind; active_limit = limit; active_next = counter + 1;
        if (job.verts) { check.job = job; check.pending = 1; }
        return resume[kind];   // the engine's own loop runs and writes the real output
    }
    ++runs[kind]; vertices[kind] += job.verts;
#ifdef GANGSTAR_HIDDEN_CHECK
    { void gangstar_hidden_check_skin(const void *, unsigned, unsigned);
      gangstar_hidden_check_skin(job.dst[0], (unsigned)job.dst_stride[0], job.verts); }
#endif
    skin_job(&job);
    return so_mod.text_base + exits[kind];
}
uint32_t gangstar_skin_dispatch_all(const uint32_t *r, const uint8_t *frame) { return dispatch(0, r, frame); }
uint32_t gangstar_skin_dispatch_pn(const uint32_t *r, const uint8_t *frame) { return dispatch(1, r, frame); }
uint32_t gangstar_skin_dispatch_p(const uint32_t *r, const uint8_t *frame) { return dispatch(2, r, frame); }

/* Each thunk saves every register, builds the job from the registers and
 * the skin function's frame, and leaves through a slot below the stack so no
 * register is disturbed: the engine's loop (verify mode) or its exit block
 * then sees exactly the state it expects. Flags are set again by every
 * target before use. */
#define SKIN_THUNK(name, dispatcher) \
__attribute__((naked, target("arm"))) void name(void) { \
    __asm__ volatile( \
        "sub    sp, sp, #8\n" \
        "push   {r0-r12, lr}\n" \
        "vpush  {d0-d15}\n" \
        "vpush  {d16-d31}\n" \
        "add    r0, sp, #256\n" \
        "add    r1, sp, #320\n" \
        "bl     " #dispatcher "\n" \
        "str    r0, [sp, #312]\n" \
        "vpop   {d16-d31}\n" \
        "vpop   {d0-d15}\n" \
        "pop    {r0-r12, lr}\n" \
        "add    sp, sp, #8\n" \
        "ldr    pc, [sp, #-8]\n"); }
SKIN_THUNK(gangstar_skin_thunk_all, gangstar_skin_dispatch_all)
SKIN_THUNK(gangstar_skin_thunk_pn, gangstar_skin_dispatch_pn)
SKIN_THUNK(gangstar_skin_thunk_p, gangstar_skin_dispatch_p)
SKIN_THUNK(gangstar_skin_exit_thunk_all, gangstar_skin_exit_all)
SKIN_THUNK(gangstar_skin_exit_thunk_pn, gangstar_skin_exit_pn)
SKIN_THUNK(gangstar_skin_exit_thunk_p, gangstar_skin_exit_p)
#undef SKIN_THUNK

void gangstar_skin_neon_report(unsigned frames) {
    if (!frames) return;
    if (verify_mode) {
        verify_pending();
        l_warn("RIO_SKIN_NEON verify jobs=%u vertices=%u mismatched_jobs=%u skipped=%u", check_jobs, check_vertices, check_mismatch, check_skipped);
        check_jobs = check_vertices = check_skipped = 0;
        return;
    }
    l_warn("RIO_SKIN_NEON runs_per_frame_x10 all=%u pn=%u p=%u vertices_per_frame all=%u pn=%u p=%u",
        (unsigned)(runs[0] * 10 / frames), (unsigned)(runs[1] * 10 / frames), (unsigned)(runs[2] * 10 / frames),
        (unsigned)(vertices[0] / frames), (unsigned)(vertices[1] / frames), (unsigned)(vertices[2] / frames));
    for (unsigned i = 0; i < 3; ++i) runs[i] = vertices[i] = 0;
#ifdef GANGSTAR_SKIN_SPLIT
    unsigned mine, helped; gangstar_fork_counts(&mine, &helped);
    l_warn("RIO_SKIN_SPLIT split_runs_per_frame_x10=%u pieces_main=%u pieces_helpers=%u", split_runs * 10 / frames, mine, helped);
    split_runs = 0;
#endif
}

void gangstar_skin_neon_install(void) {
#ifdef GANGSTAR_NEON_SKIN_VERIFY
    verify_mode = 1;
#endif
#ifdef GANGSTAR_SKIN_SPLIT
    if (!gangstar_fork_start()) l_warn("RIO_SKIN_SPLIT no helper threads: skinning stays on one core");
#endif
    if (!gangstar_skin_self_test()) { l_warn("RIO_SKIN_NEON self-test failed: skinning left on the engine's loop"); return; }
    static const struct { uint32_t head; uint32_t expected[2]; void (*thunk)(void); } heads[3] = {
        {HEAD_ALL, {0xeddc7a00, 0xeef57a40}, gangstar_skin_thunk_all},   // vldr s15,[ip]; vcmp.f32 s15,#0
        {HEAD_PN, {0xe5913004, 0xe2467004}, gangstar_skin_thunk_pn},     // ldr r3,[r1,#4]; sub r7,r6,#4
        {HEAD_P, {0xedd67a00, 0xeef57a40}, gangstar_skin_thunk_p},       // vldr s15,[r6]; vcmp.f32 s15,#0
    };
    static const uint32_t exits[3][2] = {
        {EXIT_ALL, 0xe59d00ac}, {EXIT_PN, 0xe59d00a8}, {EXIT_P, 0xe59d109c}};
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t *head = (const uint32_t *)(so_mod.text_base + heads[i].head);
        if (memcmp(head, heads[i].expected, 8) || *(const uint32_t *)(so_mod.text_base + exits[i][0]) != exits[i][1]) {
            l_warn("RIO_SKIN_NEON loop %u not recognised: skinning left on the engine's loop", i);
            return;
        }
    }
    for (unsigned i = 0; i < 3; ++i) {
        uintptr_t head = so_mod.text_base + heads[i].head;
        // Relocated head (verify mode resumes the engine's loop here): two
        // position-independent instructions, then a jump back past them.
        uint32_t code[4] = {heads[i].expected[0], heads[i].expected[1], 0xe51ff004u, (uint32_t)head + 8};
        uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
        if (target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) { l_warn("RIO_SKIN_NEON: no patch space"); return; }
        so_mod.patch_head = target + sizeof(code);
        kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
        kuKernelFlushCaches((void *)target, sizeof(code));
        resume[i] = target;
    }
    /* The position-only loop has not been checked against the engine on the
     * device (it never ran in the verify sessions): it stays on the engine's
     * code outside verify mode. */
    const unsigned hooked = verify_mode ? 3 : 2;
    for (unsigned i = 0; i < hooked; ++i) {
        uintptr_t head = so_mod.text_base + heads[i].head;
        uint32_t jump[2] = {0xe51ff004u, (uint32_t)(uintptr_t)heads[i].thunk};   // ldr pc, [pc, #-4]; .word thunk
        kuKernelCpuUnrestrictedMemcpy((void *)head, jump, sizeof(jump));
        kuKernelFlushCaches((void *)head, sizeof(jump));
    }
    if (verify_mode) {
        static void (*const exit_thunks[3])(void) = {gangstar_skin_exit_thunk_all, gangstar_skin_exit_thunk_pn, gangstar_skin_exit_thunk_p};
        for (unsigned i = 0; i < 3; ++i) {
            uintptr_t at = so_mod.text_base + exits[i][0];
            const uint32_t w0 = ((const uint32_t *)at)[0], w1 = ((const uint32_t *)at)[1];
            uint32_t code[5]; unsigned n;
            if ((w1 & 0xff000000u) == 0xeb000000u) {   // ldr r0,[sp,#x]; bl X  ->  ldr; ldr lr,=at+8; ldr pc,=X
                int32_t off = (int32_t)(w1 << 8) >> 6;
                code[0] = w0; code[1] = 0xe59fe000u; code[2] = 0xe59ff000u;
                code[3] = (uint32_t)at + 8; code[4] = (uint32_t)(at + 4 + 8 + off); n = 5;
            } else {                                   // two plain instructions, then back
                code[0] = w0; code[1] = w1; code[2] = 0xe51ff004u; code[3] = (uint32_t)at + 8; n = 4;
            }
            uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
            if (target + n * 4 > so_mod.patch_base + so_mod.patch_size) { l_warn("RIO_SKIN_NEON: no patch space"); return; }
            so_mod.patch_head = target + n * 4;
            kuKernelCpuUnrestrictedMemcpy((void *)target, code, n * 4);
            kuKernelFlushCaches((void *)target, n * 4);
            exit_resume[i] = target;
            uint32_t jump[2] = {0xe51ff004u, (uint32_t)(uintptr_t)exit_thunks[i]};
            kuKernelCpuUnrestrictedMemcpy((void *)at, jump, sizeof(jump));
            kuKernelFlushCaches((void *)at, sizeof(jump));
        }
    }
    l_info("RIO_SKIN_NEON installed verify=%u", verify_mode);
}
#endif
