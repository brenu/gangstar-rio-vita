#ifndef GANGSTAR_SCRIPT_PACE_H
#define GANGSTAR_SCRIPT_PACE_H
#include <stdint.h>

#define RIO_SCRIPT_PACE_BUDGET_US 10000u
#define RIO_SCRIPT_PACE_HELD 16u

typedef struct {
    unsigned frame, started;
    uint64_t first_us;
    struct { uint32_t command; unsigned frame; } held[RIO_SCRIPT_PACE_HELD];
    unsigned next;
} RioScriptPace;

/* Called before each command update. Returns 1 to hold the command until the
 * next frame: the frame's scripts have used the budget, and this command was
 * not already held on the previous frame. */
static inline int rio_script_pace_check(RioScriptPace *p, unsigned frame, uint32_t command, uint64_t now) {
    if (!p->started || p->frame != frame) {
        p->started = 1; p->frame = frame; p->first_us = now;
        return 0;
    }
    if (now - p->first_us < RIO_SCRIPT_PACE_BUDGET_US) return 0;
    for (unsigned i = 0; i < RIO_SCRIPT_PACE_HELD; ++i)
        if (p->held[i].command == command && p->held[i].frame + 1 == frame) return 0;
    for (unsigned i = 0; i < RIO_SCRIPT_PACE_HELD; ++i)
        if (p->held[i].command == command && p->held[i].frame == frame) return 1;
    p->held[p->next].command = command;
    p->held[p->next].frame = frame;
    p->next = (p->next + 1) % RIO_SCRIPT_PACE_HELD;
    return 1;
}

void gangstar_script_pace_install(void);
void gangstar_script_pace_frame(unsigned frame);
int gangstar_script_pace_defer(uint32_t command);
extern unsigned gangstar_script_pace_deferred;
#endif
