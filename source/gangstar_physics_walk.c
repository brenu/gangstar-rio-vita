/* Cheaper walks over the physics world's lists (Box2D), with the same result.
 *
 * Every step goes through all contacts and all moving bodies several times, and
 * most of them need nothing: the contact is between resting bodies, or the body
 * is asleep. Each is a separate allocation, so the time goes on waiting for
 * memory. Last step's order is used to fetch them early; it is only a hint, and
 * the lists themselves are still what is followed.
 *
 *  - b2ContactManager::Collide (0x96a68c), whole;
 *  - b2World::Solve (0x96c174): clearing the contacts' island flag, finding the
 *    next body to start an island from, and finding the next body that moved. */
#if defined(GANGSTAR_PHYSICS_WALK) && defined(__vita__)
#include "gangstar_redirect.h"
#include "utils/logger.h"

static inline uint32_t w(uintptr_t address) { return *(const volatile uint32_t *)address; }
static inline uint32_t half(uintptr_t address) { return *(const volatile uint16_t *)address; }
static inline void put(uintptr_t address, uint32_t value) { *(volatile uint32_t *)address = value; }
static inline float real(uintptr_t address) { return *(const float *)address; }
static inline void fetch(uintptr_t address) { __builtin_prefetch((const void *)address); }

#define LIST_MAX 1024u
#define AHEAD 4u
static struct { uintptr_t contact, a, b, body_a, body_b; } contacts[LIST_MAX];
static uintptr_t bodies[LIST_MAX];
static unsigned contact_known, body_known, steps, contacts_walked, contacts_idle, updated, destroyed, bodies_walked;
static uintptr_t engine_collide;

#ifdef GANGSTAR_PHYSICS_WALK_VERIFY
static struct { uintptr_t contact; int destroy; } expected[LIST_MAX];
static unsigned expected_count, expected_next, checked_contacts, checked_seeds, checked_moved, mismatched;
static int predicting;
static uintptr_t next_seed, next_moved;
static void mismatch(const char *what, uint32_t engine, uint32_t mine) {
    if (mismatched++ < 8) l_warn("RIO_PHYSICS mismatch %s engine=%08x mine=%08x", what, (unsigned)engine, (unsigned)mine);
}
#endif

/* Contact: flags +4, next +12, fixtures +48 and +52. Fixture: body +32, proxy
 * +48. Body: type +0, flags +4 (10 bits of island number, 0x400 awake, 0x4000
 * active), next +116. */
static void collide(uintptr_t manager) {
    const uint32_t base = so_mod.text_base;
    const unsigned known = contact_known;
    unsigned n = 0;
    for (uintptr_t c = w(manager + 60), next; c; c = next) {
        if (n + 2 * AHEAD < known) { fetch(contacts[n + 2 * AHEAD].contact); fetch(contacts[n + 2 * AHEAD].contact + 48);
            fetch(contacts[n + AHEAD].a + 32); fetch(contacts[n + AHEAD].b + 32);
            fetch(contacts[n + AHEAD].body_a); fetch(contacts[n + AHEAD].body_b); }
        const uintptr_t a = w(c + 48), b = w(c + 52), body_a = w(a + 32), body_b = w(b + 32);
        if (n < LIST_MAX) { contacts[n].contact = c; contacts[n].a = a; contacts[n].b = b; contacts[n].body_a = body_a; contacts[n].body_b = body_b; }
        ++n;
        if (!((half(body_a + 4) | half(body_b + 4)) & 0x400)) { ++contacts_idle; next = w(c + 12); continue; }
        int keep = 1;
        if (w(c + 4) & 8) {
            keep = ((int (*)(uintptr_t, uintptr_t))(base + 0x969e24u))(body_b, body_a);
            const uintptr_t filter = w(manager + 68);
            if (keep && filter) keep = ((int (*)(uintptr_t, uintptr_t, uintptr_t))w(w(filter) + 8))(filter, a, b);
#ifdef GANGSTAR_PHYSICS_WALK_VERIFY
            if (!predicting)
#endif
            if (keep) put(c + 4, w(c + 4) & ~8u);
        }
        if (keep) {
            const uintptr_t nodes = w(manager + 4), pb = nodes + w(b + 48) * 40, pa = nodes + w(a + 48) * 40;
            // Two boxes on the ground, and the height range this engine added.
            if (real(pb) - real(pa + 8) > 0.0f || real(pb + 4) - real(pa + 12) > 0.0f ||
                real(pa) - real(pb + 8) > 0.0f || real(pa + 4) - real(pb + 12) > 0.0f ||
                real(pa + 16) > real(pb + 20) || real(pb + 16) > real(pa + 20)) keep = 0;
        }
#ifdef GANGSTAR_PHYSICS_WALK_VERIFY
        if (predicting) {
            if (expected_count < LIST_MAX) { expected[expected_count].contact = c; expected[expected_count++].destroy = !keep; }
            next = w(c + 12); continue;
        }
#endif
        if (keep) {
            ((void (*)(uintptr_t, uintptr_t))(base + 0x96e084u))(c, w(manager + 72));
            ++updated; next = w(c + 12);
        } else {
            next = w(c + 12); ++destroyed;
            ((void (*)(uintptr_t, uintptr_t))(base + 0x96a594u))(manager, c);
        }
    }
    contact_known = n < LIST_MAX ? n : LIST_MAX;
    contacts_walked += n; ++steps;
}

uint32_t gangstar_physics_clear(const uint32_t *r) {
    unsigned n = 0;
    for (uintptr_t c = r[3]; c; c = w(c + 12)) {
        if (n + AHEAD < contact_known) fetch(contacts[n + AHEAD].contact);
        ++n; put(c + 4, w(c + 4) & ~1u);
    }
    return so_mod.text_base + 0x96c238u;
}

#define ISLAND_NUMBER 0x19256u
#define BODY_END 0x19258u
static unsigned scan_at;
// The first body from `body` that Solve would start an island from, or `end`.
static uintptr_t find_seed(uintptr_t world, uintptr_t body, uintptr_t end, int first) {
    const uint32_t island = (uint32_t)(int32_t)(int16_t)half(world + ISLAND_NUMBER);
    if (first) { body_known = scan_at < LIST_MAX ? scan_at : LIST_MAX; bodies_walked += scan_at; }   // the previous step's
    unsigned n = first ? 0 : scan_at;
    for (; body != end; body = w(body + 116)) {
        if (n + AHEAD < body_known) { fetch(bodies[n + AHEAD]); fetch(bodies[n + AHEAD] + 116); }
        const uint32_t flags = half(body + 4);
        if (n < LIST_MAX) bodies[n] = body;
        ++n;   // also for the one found: the engine carries on from the body after it
        if ((flags & 0x3ff) != island && (flags & 0x4400) == 0x4400 && w(body)) break;
    }
    scan_at = n;
    return body;
}
static uintptr_t find_moved(uintptr_t world, uintptr_t body, uintptr_t end) {
    const uint32_t island = (uint32_t)(int32_t)(int16_t)half(world + ISLAND_NUMBER);
    while (body != end && ((half(body + 4) & 0x3ff) != island || !w(body))) body = w(body + 116);
    return body;
}

#ifndef GANGSTAR_PHYSICS_WALK_VERIFY
// Both stand in for the load of the body's flags that starts the engine's loop.
uint32_t gangstar_physics_seed(uint32_t *r) {
    const uintptr_t end = w(r[4] + BODY_END), from = r[6], body = find_seed(r[4], from, end, from == w(r[4] + 0x19228u));
    r[6] = body; r[0] = end;
    if (body == end) return so_mod.text_base + 0x96c520u;
    r[2] = half(body + 4);
    return so_mod.text_base + 0x96c2d8u;
}
uint32_t gangstar_physics_moved(uint32_t *r) {
    const uintptr_t end = r[1], body = find_moved(r[4], r[5], end);
    r[5] = body;
    if (body == end) return so_mod.text_base + 0x96c598u;
    r[3] = half(body + 4);
    return so_mod.text_base + 0x96c568u;
}
#endif
#define WALK_THUNK(name, handler, before_leaving) \
__attribute__((naked, target("arm"))) static void name(void) { \
    __asm__ volatile( \
        "push   {r0-r12, lr}\n" \
        "mov    r0, sp\n" \
        "bl     " #handler "\n" \
        "mov    lr, r0\n" \
        "pop    {r0-r12}\n" \
        "add    sp, sp, #4\n" \
        before_leaving \
        "bx     lr\n"); }
WALK_THUNK(clear_thunk, gangstar_physics_clear, "")

#ifdef GANGSTAR_PHYSICS_WALK_VERIFY
static uintptr_t no_body(void) { return ~(uintptr_t)0; }
static void check_collide(uintptr_t manager) {
    expected_count = expected_next = 0;
    predicting = 1; collide(manager); predicting = 0;
    ((void (*)(uintptr_t))engine_collide)(manager);
    if (expected_next != expected_count) mismatch("contacts", expected_next, expected_count);
}
static void check_action(uintptr_t contact, int destroy) {
    const unsigned i = expected_next++; ++checked_contacts;
    if (i >= expected_count) mismatch("extra contact", contact, i);
    else if (expected[i].contact != contact) mismatch("contact order", contact, expected[i].contact);
    else if (expected[i].destroy != destroy) mismatch("contact action", destroy, expected[i].destroy);
}
static void check_update(uintptr_t contact, uintptr_t listener) {
    check_action(contact, 0); ((void (*)(uintptr_t, uintptr_t))(so_mod.text_base + 0x96e084u))(contact, listener);
}
static void check_destroy(uintptr_t manager, uintptr_t contact) {
    check_action(contact, 1); ((void (*)(uintptr_t, uintptr_t))(so_mod.text_base + 0x96a594u))(manager, contact);
}
// The engine scans; what it reaches is compared with what was predicted.
uint32_t gangstar_physics_seed(uint32_t *r) {
    if (next_seed == no_body()) next_seed = find_seed(r[4], r[6], w(r[4] + BODY_END), r[6] == w(r[4] + 0x19228u));
    r[2] = half(r[6] + 4);
    return so_mod.text_base + 0x96c2d8u;
}
uint32_t gangstar_physics_seed_found(uint32_t *r) {
    ++checked_seeds; if (next_seed != r[6]) mismatch("island start", r[6], next_seed);
    next_seed = no_body(); r[3] = 0;
    return so_mod.text_base + 0x96c30cu;
}
uint32_t gangstar_physics_moved(uint32_t *r) {
    if (next_moved == no_body()) next_moved = find_moved(r[4], r[5], r[1]);
    r[3] = half(r[5] + 4);
    return so_mod.text_base + 0x96c568u;
}
static void check_moved(uintptr_t body) {
    ++checked_moved; if (next_moved != body) mismatch("moved body", body, next_moved);
    next_moved = no_body();
    ((void (*)(uintptr_t))(so_mod.text_base + 0x96a108u))(body);
}
uint32_t gangstar_physics_scans_done(uint32_t *r) {
    const uintptr_t end = w(r[4] + BODY_END);
    if (next_seed != no_body() && next_seed != end) mismatch("last island", end, next_seed);
    if (next_moved != no_body() && next_moved != end) mismatch("last moved", end, next_moved);
    next_seed = next_moved = no_body();
    return so_mod.text_base + 0x96c59cu;
}
WALK_THUNK(seed_found_thunk, gangstar_physics_seed_found, "")
WALK_THUNK(scans_done_thunk, gangstar_physics_scans_done, "ldr r3, [sp, #16]\n")
#endif
WALK_THUNK(seed_thunk, gangstar_physics_seed, "")
WALK_THUNK(moved_thunk, gangstar_physics_moved, "")

#ifdef GANGSTAR_PHYSICS_WALK_COMPARE
/* Diagnostic: switches between the engine's walks and these every 32 steps and
 * times the whole step, so both are measured on the same drive. */
#include <psp2/kernel/processmgr.h>
static const uint32_t sites[3] = {0x96c218u, 0x96c2d4u, 0x96c564u};
static uint32_t site_words[2][3];
static uintptr_t engine_step;
static int ours = 1;
static uint64_t step_us[2][4]; static unsigned step_runs[2][4], step_total;
static void collide_either(uintptr_t manager) {
    if (ours) collide(manager); else ((void (*)(uintptr_t))engine_collide)(manager);
}
static void timed_step(uintptr_t world, uint32_t dt, int velocity, int position) {
    static unsigned size;   // by number of bodies, since the two halves of a drive differ
    if (!(step_total++ & 31)) {
        // The count lags by a switch at most: it is only taken when these walks run.
        if (ours) size = body_known < 50 ? 0 : body_known < 250 ? 1 : body_known < 500 ? 2 : 3;
        ours = !ours;
        for (unsigned i = 0; i < 3; ++i) {
            void *at = (void *)(so_mod.text_base + sites[i]);
            kuKernelCpuUnrestrictedMemcpy(at, &site_words[ours][i], 4); kuKernelFlushCaches(at, 4);
        }
    }
    const uint64_t begin = sceKernelGetProcessTimeWide();
    ((void (*)(uintptr_t, uint32_t, int, int))engine_step)(world, dt, velocity, position);
    step_us[ours][size] += sceKernelGetProcessTimeWide() - begin; ++step_runs[ours][size];
}
#endif

void gangstar_physics_walk_install(void) {
#ifdef GANGSTAR_PHYSICS_WALK_VERIFY
    next_seed = next_moved = no_body();
    if (!gangstar_redirect(0x96a7c8u, 0xeb000e2du, check_update, 1) || !gangstar_redirect(0x96a7e8u, 0xebffff69u, check_destroy, 1) ||
        !gangstar_redirect(0x96c308u, 0xe3a03000u, seed_found_thunk, 0) || !gangstar_redirect(0x96c5bcu, w(so_mod.text_base + 0x96c5bcu), check_moved, 1) ||
        !gangstar_redirect(0x96c598u, 0xe59d3010u, scans_done_thunk, 0)) { l_warn("RIO_PHYSICS not recognised: not checking"); return; }
    engine_collide = gangstar_wrap(0x96a68cu, 0xe92d41f0u, check_collide);
#else
#ifdef GANGSTAR_PHYSICS_WALK_COMPARE
    for (unsigned i = 0; i < 3; ++i) site_words[0][i] = w(so_mod.text_base + sites[i]);
    engine_collide = gangstar_wrap(0x96a68cu, 0xe92d41f0u, collide_either);
#else
    engine_collide = gangstar_wrap(0x96a68cu, 0xe92d41f0u, collide);
#endif
#endif
    if (!engine_collide || !gangstar_redirect(0x96c218u, 0xe3530000u, clear_thunk, 0) ||
        !gangstar_redirect(0x96c2d4u, 0xe1d620b4u, seed_thunk, 0) || !gangstar_redirect(0x96c564u, 0xe1d530b4u, moved_thunk, 0))
        { l_warn("RIO_PHYSICS some walks not recognised: left to the engine"); return; }
#ifdef GANGSTAR_PHYSICS_WALK_COMPARE
    for (unsigned i = 0; i < 3; ++i) site_words[1][i] = w(so_mod.text_base + sites[i]);
    if (!(engine_step = gangstar_wrap(0x96cc78u, 0xe92d41f0u, timed_step))) l_warn("RIO_PHYSICS step not recognised: not comparing");
#endif
}
void gangstar_physics_walk_report(unsigned frames) {
    if (!frames || !steps) return;
    l_warn("RIO_PHYSICS per_step contacts=%u idle=%u updated=%u destroyed_x10=%u bodies=%u steps_x10=%u", contacts_walked / steps, contacts_idle / steps,
        updated / steps, destroyed * 10 / steps, bodies_walked / steps, steps * 10 / frames);
#ifdef GANGSTAR_PHYSICS_WALK_VERIFY
    l_warn("RIO_PHYSICS verify contacts=%u island_starts=%u moved=%u mismatched=%u", checked_contacts, checked_seeds, checked_moved, mismatched);
#endif
#ifdef GANGSTAR_PHYSICS_WALK_COMPARE
    static const char *const sizes[4] = {"0-49", "50-249", "250-499", "500+"};
    for (unsigned i = 0; i < 4; ++i) if (step_runs[0][i] && step_runs[1][i])
        l_warn("RIO_PHYSICS compare bodies=%s engine_ns=%u ours_ns=%u engine_steps=%u our_steps=%u", sizes[i],
            (unsigned)(step_us[0][i] * 1000 / step_runs[0][i]), (unsigned)(step_us[1][i] * 1000 / step_runs[1][i]), step_runs[0][i], step_runs[1][i]);
#endif
    steps = contacts_walked = contacts_idle = updated = destroyed = bodies_walked = 0;
}
#endif
