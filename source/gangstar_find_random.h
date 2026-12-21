#ifndef GANGSTAR_FIND_RANDOM_H
#define GANGSTAR_FIND_RANDOM_H
#include <stdint.h>

/* ScriptCommands::ObjectFindRandom::update walks every level object of a
 * category each call, testing type, distance to the player and name. While
 * nothing matches it returns 0 and Script::update calls it again next frame,
 * so a waiting command rescans the whole list every frame.
 *
 * After an empty scan, the same command is answered "still running" without
 * scanning until RIO_FIND_RANDOM_RETRY_US has passed. A command's first scan
 * and every scan after a success run at once; a match is found at most one
 * retry interval later than before. */
#define RIO_FIND_RANDOM_RETRY_US 200000u
#define RIO_FIND_RANDOM_SLOTS 16u

typedef struct {
    struct { uint32_t command; uint64_t retry_at; } slot[RIO_FIND_RANDOM_SLOTS];
    unsigned next;
} RioFindRandom;

// 1: skip this update (answer "still running") without scanning.
static inline int rio_find_random_skip(const RioFindRandom *t, uint32_t command, uint64_t now) {
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i)
        if (t->slot[i].command == command) return now < t->slot[i].retry_at;
    return 0;
}

// Records a scan's outcome: an empty scan waits, a found object clears the slot.
static inline void rio_find_random_result(RioFindRandom *t, uint32_t command, uint64_t now, int found) {
    unsigned free_slot = RIO_FIND_RANDOM_SLOTS;
    for (unsigned i = 0; i < RIO_FIND_RANDOM_SLOTS; ++i) {
        if (t->slot[i].command == command) {
            if (found) t->slot[i].command = 0;
            else t->slot[i].retry_at = now + RIO_FIND_RANDOM_RETRY_US;
            return;
        }
        if (!t->slot[i].command && free_slot == RIO_FIND_RANDOM_SLOTS) free_slot = i;
    }
    if (found || !command) return;
    if (free_slot == RIO_FIND_RANDOM_SLOTS) {
        free_slot = t->next;
        t->next = (t->next + 1) % RIO_FIND_RANDOM_SLOTS;
    }
    t->slot[free_slot].command = command;
    t->slot[free_slot].retry_at = now + RIO_FIND_RANDOM_RETRY_US;
}

void gangstar_find_random_install(void);
void gangstar_find_random_report(void);
#endif
