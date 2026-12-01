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
void gangstar_glq_report(void);
#endif
