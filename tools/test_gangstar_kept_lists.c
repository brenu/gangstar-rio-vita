// Kept triangle lists: random draws and rewrites; the GPU reads each frame's lists three frames late.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../source/gangstar_kept_lists.h"
#include "../lib/vitagl/source/utils/index_copy_max.h"
#define SLOTS 150u
#define LARGEST 16000u
static uint16_t source[SLOTS][LARGEST], gpu[RIO_KEPT_PAGE * RIO_KEPT_PAGES / 2];
static uint32_t length[SLOTS];
static RioKeptLists k;
typedef struct { const uint16_t *at; uint32_t count, hash; } Draw;
static Draw late[4][64]; static unsigned lates[4];
static uint32_t hash(const uint16_t *p, uint32_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ *p++) * 16777619u; return h; }
static unsigned long run(int forget, unsigned *kept_draws) {
    unsigned long wrong = 0; *kept_draws = 0; srand(5); memset(&k, 0, sizeof(k)); memset(lates, 0, sizeof(lates));
    for (unsigned i = 0; i < SLOTS; ++i) { length[i] = 3u + (unsigned)rand() % (i % 9 ? 3000u : LARGEST - 3); for (unsigned j = 0; j < LARGEST; ++j) source[i][j] = (uint16_t)rand(); }
    for (uint32_t frame = 1; frame < 6000; ++frame) {
        const unsigned q = frame % 4, first = frame / 150 * 13 % SLOTS;
        for (unsigned i = 0; i < lates[q]; ++i) wrong += hash(late[q][i].at, late[q][i].count) != late[q][i].hash;   // drawn 4 frames ago, read until now
        lates[q] = 0;
        for (unsigned n = 0; n < 40; ++n) {
            const unsigned s = (first + n) % SLOTS;
            if (rand() % 100 < (n == 7 ? 100 : 2)) {          // rewritten before it is drawn; one list in every frame
                if (rand() % 2) length[s] = 3u + (unsigned)rand() % 3000u;
                for (unsigned j = 0; j < length[s]; ++j) source[s][j] = (uint16_t)rand();
                if (!forget || rand() % 50) rio_kept_written(&k, (uintptr_t)source[s], (uintptr_t)source[s] + length[s] * 2, frame);
            }
            RioKeptList *l; const int what = rio_kept_draw(&k, (uintptr_t)source[s], length[s], frame, &l);
            if (!what) continue;
            uint16_t *to = gpu + l->page * RIO_KEPT_PAGE / 2;
            assert(l->page + l->pages <= (int)RIO_KEPT_PAGES && length[s] * 2 <= l->pages * RIO_KEPT_PAGE);
            if (what == 2) l->highest = rio_index_copy_max16(to, source[s], length[s]); else ++*kept_draws;
            uint32_t hi = 0; for (unsigned j = 0; j < length[s]; ++j) if (source[s][j] > hi) hi = source[s][j];
            wrong += memcmp(to, source[s], length[s] * 2) != 0 || hi != l->highest;
            late[q][lates[q]++] = (Draw){to, length[s], hash(to, length[s])};
        }
    }
    return wrong;
}
int main(void) {
    unsigned used; const unsigned long bad = run(0, &used);
    assert(!bad && used > 100000);
    unsigned ignored; assert(run(1, &ignored) > 0);              // a missed write must be caught
    printf("kept lists: %u reused draws all correct, also while the GPU was still reading; a missed write is caught\n", used);
}
