// Bones shared by several channels: no two cores may touch the same bone, and
// no change flag may be lost. Built with the thread sanitizer.
#include "../source/gangstar_fork.h"
#include "../source/gangstar_pose_split.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct { uint32_t flags; float value[3]; } Bone;
static Bone bones[90]; static RioPoseItem items[256]; static unsigned count;
static void piece(const void *unused, unsigned p) {
    (void)unused;
    for (unsigned i = 0; i < count; ++i) if (items[i].piece == p) {
        Bone *b = (Bone *)items[i].target;
        b->flags |= 1u << items[i].info; b->value[items[i].info] = (float)i;   // not atomic, like the engine's
    }
}
int main(void) {
    assert(gangstar_fork_start());
    for (unsigned round = 0; round < 20000; ++round) {
        const unsigned used = 1 + round % 85; count = 0;
        memset(bones, 0, sizeof(bones));
        for (unsigned kind = 0; kind < 3; ++kind) for (unsigned b = 0; b < used; ++b)
            items[count++] = (RioPoseItem){.target = (uintptr_t)&bones[b], .info = kind};
        gangstar_pose_assign(items, count, 6);
        gangstar_fork_run(piece, NULL, 6);
        for (unsigned b = 0; b < used; ++b) {
            assert(bones[b].flags == 7);
            for (unsigned kind = 0; kind < 3; ++kind) assert(bones[b].value[kind] == (float)(kind * used + b));
        }
    }
    puts("Split poses: 20000 skeletons, one core per bone, no lost change flags");
    return 0;
}
