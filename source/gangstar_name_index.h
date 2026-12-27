/* Index of game objects by name (GANGSTAR_NAME_INDEX).
 *
 * GameObjectList::GetGameObjectByName walks a linked list and compares every
 * object's name. A script command looks its target up this way through up to
 * five lists; on the Vita one lookup took about 0.8 ms, and 28 ms of a 38 ms
 * script lock. The index gives the same answer: the object of that list with
 * that exact name that was appended first. Lists only ever append, remove and
 * clear, so append order is list order.
 *
 * This header is the bookkeeping alone, so it can be tested on the PC. */
#ifndef GANGSTAR_NAME_INDEX_H
#define GANGSTAR_NAME_INDEX_H
#include <stdint.h>
#include <string.h>

#define RIO_NAME_ENTRIES 8192u
#define RIO_NAME_BUCKETS 2048u   // power of two
#define RIO_NAME_NONE 0xffffu

typedef struct { uintptr_t object, list; uint32_t hash, order; uint16_t next_name, next_object; } RioNameEntry;
typedef struct {
    RioNameEntry entry[RIO_NAME_ENTRIES];
    uint16_t by_name[RIO_NAME_BUCKETS], by_object[RIO_NAME_BUCKETS];
    uint32_t order;
    unsigned free_head, used, peak, full;
} RioNameIndex;

static inline uint32_t rio_name_hash(const char *name) {
    uint32_t h = 2166136261u;
    if (name) for (; *name; ++name) h = (h ^ (unsigned char)*name) * 16777619u;
    return h;
}
static inline unsigned rio_name_bucket(uint32_t hash) { return (hash ^ (hash >> 15)) & (RIO_NAME_BUCKETS - 1); }
static inline unsigned rio_object_bucket(uintptr_t object) {
    return (unsigned)(((uint32_t)(object >> 3) * 2654435761u) >> 21) & (RIO_NAME_BUCKETS - 1);
}
static inline void rio_name_index_init(RioNameIndex *x) {
    for (unsigned i = 0; i < RIO_NAME_BUCKETS; ++i) x->by_name[i] = x->by_object[i] = RIO_NAME_NONE;
    for (unsigned i = 0; i < RIO_NAME_ENTRIES; ++i) x->entry[i].next_object = (uint16_t)(i + 1 < RIO_NAME_ENTRIES ? i + 1 : RIO_NAME_NONE);
    x->free_head = 0; x->order = 0; x->used = x->peak = x->full = 0;
}
static inline void rio_name_unlink(RioNameIndex *x, unsigned i) {
    uint16_t *link = &x->by_name[rio_name_bucket(x->entry[i].hash)];
    while (*link != i) link = &x->entry[*link].next_name;
    *link = x->entry[i].next_name;
}
static inline void rio_name_link(RioNameIndex *x, unsigned i) {
    uint16_t *head = &x->by_name[rio_name_bucket(x->entry[i].hash)];
    x->entry[i].next_name = *head; *head = (uint16_t)i;
}
static inline void rio_name_index_remove(RioNameIndex *x, uintptr_t object) {
    uint16_t *link = &x->by_object[rio_object_bucket(object)];
    while (*link != RIO_NAME_NONE && x->entry[*link].object != object) link = &x->entry[*link].next_object;
    if (*link == RIO_NAME_NONE) return;
    const unsigned i = *link;
    rio_name_unlink(x, i);
    *link = x->entry[i].next_object;
    x->entry[i].next_object = (uint16_t)x->free_head; x->free_head = i; --x->used;
}
/* The object was appended to the list. When there is no room the index is
 * marked full for good: it could no longer say that a name is absent. */
static inline void rio_name_index_add(RioNameIndex *x, uintptr_t list, uintptr_t object, const char *name) {
    rio_name_index_remove(x, object);
    if (x->free_head == RIO_NAME_NONE) { x->full = 1; return; }
    const unsigned i = x->free_head;
    x->free_head = x->entry[i].next_object;
    x->entry[i] = (RioNameEntry){ object, list, rio_name_hash(name), ++x->order, 0, 0 };
    uint16_t *head = &x->by_object[rio_object_bucket(object)];
    x->entry[i].next_object = *head; *head = (uint16_t)i;
    rio_name_link(x, i);
    if (++x->used > x->peak) x->peak = x->used;
}
static inline void rio_name_index_rename(RioNameIndex *x, uintptr_t object, const char *name) {
    for (unsigned i = x->by_object[rio_object_bucket(object)]; i != RIO_NAME_NONE; i = x->entry[i].next_object)
        if (x->entry[i].object == object) {
            rio_name_unlink(x, i); x->entry[i].hash = rio_name_hash(name); rio_name_link(x, i);
            return;
        }
}
static inline void rio_name_index_clear(RioNameIndex *x, uintptr_t list) {
    for (unsigned b = 0; b < RIO_NAME_BUCKETS; ++b)
        for (unsigned i = x->by_name[b]; i != RIO_NAME_NONE;) {
            const unsigned next = x->entry[i].next_name;
            if (x->entry[i].list == list) rio_name_index_remove(x, x->entry[i].object);
            i = next;
        }
}
/* The list's first object with this exact name, or 0. name_of reads an object's current name. */
static inline uintptr_t rio_name_index_find(const RioNameIndex *x, uintptr_t list, const char *name, const char *(*name_of)(uintptr_t)) {
    const uint32_t hash = rio_name_hash(name);
    uintptr_t found = 0; uint32_t order = 0;
    for (unsigned i = x->by_name[rio_name_bucket(hash)]; i != RIO_NAME_NONE; i = x->entry[i].next_name) {
        const RioNameEntry *e = &x->entry[i];
        if (e->hash != hash || e->list != list || (found && e->order > order)) continue;
        const char *current = name_of(e->object);
        if (current && !strcmp(current, name)) { found = e->object; order = e->order; }
    }
    return found;
}
/* The objects that react when another one leaves the game. The engine tells every
 * object in its lists (about 4,000), but for most kinds that function is empty.
 * Kept in append order, which is list order. */
#define RIO_REACTORS 1024u
typedef struct { uintptr_t object, list; uint32_t order; unsigned simple; } RioReactor;   // simple: GameObject::notifyDespawned
typedef struct { RioReactor entry[RIO_REACTORS]; unsigned count, full, version; uint32_t order; } RioReactors;
static inline void rio_reactors_remove(RioReactors *r, uintptr_t object) {
    for (unsigned i = 0; i < r->count; ++i)
        if (r->entry[i].object == object) {
            memmove(&r->entry[i], &r->entry[i + 1], (r->count - i - 1) * sizeof(r->entry[0]));
            --r->count; ++r->version; return;
        }
}
static inline void rio_reactors_add(RioReactors *r, uintptr_t list, uintptr_t object, unsigned simple) {
    rio_reactors_remove(r, object);
    if (r->count == RIO_REACTORS) { r->full = 1; return; }
    r->entry[r->count++] = (RioReactor){ object, list, ++r->order, simple }; ++r->version;
}
static inline void rio_reactors_clear(RioReactors *r, uintptr_t list) {
    unsigned kept = 0;
    for (unsigned i = 0; i < r->count; ++i) if (r->entry[i].list != list) r->entry[kept++] = r->entry[i];
    r->count = kept; ++r->version;
}
/* The next one of a list, also when a call in between changed the lists. Start with a zeroed cursor. */
typedef struct { unsigned at, version, started; uint32_t order; } RioReactorCursor;
static inline uintptr_t rio_reactors_next(const RioReactors *r, uintptr_t list, RioReactorCursor *c) {
    if (!c->started || c->version != r->version) { c->started = 1; c->version = r->version; c->at = 0; }
    for (; c->at < r->count; ++c->at) {
        const RioReactor *e = &r->entry[c->at];
        if (e->list == list && e->order > c->order) { c->order = e->order; ++c->at; return e->object; }
    }
    return 0;
}
void gangstar_name_index_install(void);
void gangstar_name_index_report(void);
#endif
