#ifndef GANGSTAR_POSE_SPLIT_H
#define GANGSTAR_POSE_SPLIT_H
#include <stdint.h>
/* One animation channel to blend and write to its bone. Channels of the same
 * bone (position, rotation, scale) all OR into that bone's change flags, so
 * they must run on the same core, in order. */
typedef struct { uintptr_t target, channel, source, info, hint; uint8_t piece, constant; } RioPoseItem;
/* Assigns pieces so that a target is never shared by two of them. */
static inline void gangstar_pose_assign(RioPoseItem *items, unsigned count, unsigned pieces) {
    for (unsigned i = 0; i < count; ++i)
        items[i].piece = (uint8_t)((((uint32_t)(items[i].target >> 3) * 2654435761u) >> 16) % pieces);
}
#endif
