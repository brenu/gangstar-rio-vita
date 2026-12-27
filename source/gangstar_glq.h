#ifndef GANGSTAR_GLQ_H
#define GANGSTAR_GLQ_H
/* GL worker thread (GANGSTAR_GL_QUEUE). The game calls GL only from its frame
 * thread (census 27 Nov 2026: ~1,240 calls and ~47 draws per frame, no other
 * thread). Hot calls are recorded into a single-producer ring and executed by a
 * worker thread on another core; everything else first drains the ring and then
 * runs on the calling thread, so vitaGL never runs on two threads at once.
 *
 * Data that the engine may change after a call returns is copied when recorded:
 * uniform arrays, glBufferSubData data, client-side indices, and vertex streams
 * in the engine's temporary heap or on the frame thread's stack. The worker's
 * vitaGL then snapshots those copies into GPU memory as it did before. */
#include <stddef.h>
#include <stdint.h>

#define GLQ_MAX_ATTRIBS 16

// Install the ring's GOT entries (call after imports resolve, before the game runs).
struct so_module;
void gangstar_glq_install(struct so_module *mod);
// Start the worker once vitaGL is initialised; until then every call is direct.
void gangstar_glq_start(void);
int gangstar_glq_running(void);
// Wait until every recorded call has executed. Safe to call when not running.
void gangstar_glq_drain(void);
// Queue the frame's swap; returns once at most one earlier frame is still queued.
void gangstar_glq_swap(void (*swap)(void));
// Frame-thread clear at the start of each frame, through the ring.
void gangstar_glq_clear(float r, float g, float b, float a, unsigned mask);
// True for addresses inside the ring's copied data (vitaGL must snapshot them).
int gangstar_glq_owns(uintptr_t address, uintptr_t *end);
void gangstar_glq_report(unsigned frames);
uint32_t gangstar_glq_consumed(void);      // ring position the worker has finished
int gangstar_glq_is_frame_thread(void);
int gangstar_glq_is_worker(void);
// Run fn(argument), which may call vitaGL, in order with the queued GL calls:
// on the worker when it runs, at once otherwise. Frame thread only.
void gangstar_glq_call(void (*fn)(void *), void *argument);
// GANGSTAR_GL_QUEUE_COMPARE: call once per frame after the swap. Switches the
// setups every second and logs frame times and what the queue did.
void gangstar_glq_compare_frame(void);
// While the worker draws: what the frame thread decided about that draw.
int gangstar_glq_replay_settled(unsigned attribute);
const uint16_t *gangstar_glq_replay_list(uint32_t *highest);
/* The port's own vitaGL calls bypass the game's patched imports, so each must
 * wait for the worker first: put this before any gl or vgl call in port code. */
#ifdef GANGSTAR_GL_QUEUE
#define GANGSTAR_GL_SYNC() gangstar_glq_drain()
#else
#define GANGSTAR_GL_SYNC() ((void)0)
#endif
#endif
