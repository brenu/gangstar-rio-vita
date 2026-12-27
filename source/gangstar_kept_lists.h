#ifndef GANGSTAR_KEPT_LISTS_H
#define GANGSTAR_KEPT_LISTS_H
/* Which triangle lists have a copy in GPU memory, and where. No engine or
 * system calls, so the PC test runs exactly this. Used by one thread only. */
#include <stdint.h>
#include <string.h>
#define RIO_KEPT_PAGE 2048u
#define RIO_KEPT_PAGES 256u               // 512 KB
#define RIO_KEPT_LISTS 128u
#ifdef GANGSTAR_GL_QUEUE
#define RIO_KEPT_REST 5u                  // the GL worker runs up to a frame behind
#else
#define RIO_KEPT_REST 4u                  // frames until the GPU can no longer be reading a dropped copy
#endif
#define RIO_KEPT_IDLE 30u                 // not drawn for this long: may make room
typedef struct { uintptr_t at; uint32_t count, highest, drawn; uint16_t page, pages; } RioKeptList;   // pages 0 = seen once, not copied
typedef struct { RioKeptList list[RIO_KEPT_LISTS]; uint32_t free_at[RIO_KEPT_PAGES]; unsigned last; } RioKeptLists;   // free_at: UINT32_MAX = in use
static inline void rio_kept_drop(RioKeptLists *k, RioKeptList *l, uint32_t now) {
    for (unsigned p = l->page; p < (unsigned)l->page + l->pages; ++p) k->free_at[p] = now + RIO_KEPT_REST;
    memset(l, 0, sizeof(*l));
}
static inline RioKeptList *rio_kept_find(RioKeptLists *k, uintptr_t at) {
    for (unsigned n = 0; n < RIO_KEPT_LISTS; ++n) {   // lists come in much the same order every frame
        const unsigned i = (k->last + 1 + n) % RIO_KEPT_LISTS;
        if (k->list[i].at == at) { k->last = i; return &k->list[i]; }
    }
    return NULL;
}
static inline int rio_kept_room(RioKeptLists *k, unsigned pages, uint32_t now) {
    for (unsigned p = 0, run = 0; p < RIO_KEPT_PAGES; ++p) {
        run = k->free_at[p] != UINT32_MAX && now >= k->free_at[p] ? run + 1 : 0;
        if (run == pages) return (int)(p + 1 - pages);
    }
    return -1;
}
/* The memory in [begin, end) gets new contents. */
static inline void rio_kept_written(RioKeptLists *k, uintptr_t begin, uintptr_t end, uint32_t now) {
    for (unsigned i = 0; i < RIO_KEPT_LISTS; ++i) { RioKeptList *l = &k->list[i];
        if (l->at && l->at < end && begin < l->at + l->count * 2u) rio_kept_drop(k, l, now); }
}
/* 1: draw the kept copy. 2: room was made, copy the list there now and set
 * `highest`. 0: the caller copies as usual. */
static inline int rio_kept_draw(RioKeptLists *k, uintptr_t at, uint32_t count, uint32_t now, RioKeptList **out) {
    RioKeptList *l = rio_kept_find(k, at);
    if (l && l->count != count) { rio_kept_drop(k, l, now); l = NULL; }
    if (l) {
        l->drawn = now; *out = l;
        if (l->pages) return 1;
        const uint32_t pages = (count * 2u + RIO_KEPT_PAGE - 1) / RIO_KEPT_PAGE;
        if (!count || pages > RIO_KEPT_PAGES) return 0;
        const int page = rio_kept_room(k, pages, now);
        if (page < 0) {                                    // lists out of view make room, for a later frame
            for (unsigned i = 0; i < RIO_KEPT_LISTS; ++i) if (k->list[i].pages && now - k->list[i].drawn > RIO_KEPT_IDLE) rio_kept_drop(k, &k->list[i], now);
            return 0;
        }
        for (unsigned p = 0; p < pages; ++p) k->free_at[page + p] = UINT32_MAX;
        l->page = (uint16_t)page; l->pages = (uint16_t)pages;
        return 2;
    }
    // Seen for the first time, or changed: a list that changes every frame is never kept.
    unsigned best = 0;
    for (unsigned i = 0; i < RIO_KEPT_LISTS; ++i) {
        if (!k->list[i].at) { best = i; break; }
        if (now - k->list[i].drawn > now - k->list[best].drawn) best = i;
    }
    if (k->list[best].at) { if (k->list[best].drawn == now) return 0; rio_kept_drop(k, &k->list[best], now); }
    k->list[best] = (RioKeptList){at, count, 0, now, 0, 0};
    return 0;
}
#endif
