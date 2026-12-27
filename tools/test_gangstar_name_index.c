// The index must return what a walk of the linked list would, through any mix of changes.
#include "gangstar_name_index.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct Object { char name[12]; int named, list; struct Object *next; } Object;
static Object objects[3000]; static Object *head[6]; static RioNameIndex names;
static const char *name_of(uintptr_t o) { return ((Object *)o)->named ? ((Object *)o)->name : NULL; }
static uintptr_t walk(int list, const char *name) {
    for (Object *o = head[list]; o; o = o->next) if (o->named && !strcmp(o->name, name)) return (uintptr_t)o;
    return 0;
}
static void append(int list, Object *o) { Object **p = &head[list]; while (*p) p = &(*p)->next; *p = o; o->next = NULL; o->list = list; }
static void detach(Object *o) { Object **p = &head[o->list]; while (*p != o) p = &(*p)->next; *p = o->next; o->list = -1; }
static void name(Object *o) { o->named = rand() % 50 != 0; snprintf(o->name, sizeof(o->name), "%s%d", rand() % 2 ? "Obj" : "", rand() % 700); }
static RioReactors reactors; static Object *rhead[5];
static void reactors_test(void) {   // the same objects in the same order as the lists hold them
    for (unsigned i = 0; i < 900; ++i) objects[i].list = -1;
    for (unsigned step = 0; step < 60000; ++step) {
        Object *o = &objects[rand() % 900];
        if (o->list < 0) { int l = rand() % 5; Object **p = &rhead[l]; while (*p) p = &(*p)->next; *p = o; o->next = NULL; o->list = l; rio_reactors_add(&reactors, (uintptr_t)&rhead[l], (uintptr_t)o, 0); }
        else if (rand() % 3) { Object **p = &rhead[o->list]; while (*p != o) p = &(*p)->next; *p = o->next; o->list = -1; rio_reactors_remove(&reactors, (uintptr_t)o); }
        if (step % 5000 == 4999) { for (Object *q = rhead[2]; q; q = q->next) q->list = -1; rhead[2] = NULL; rio_reactors_clear(&reactors, (uintptr_t)&rhead[2]); }
        if (step % 50) continue;
        for (int l = 0; l < 5; ++l) {
            RioReactorCursor c = {0};
            for (Object *q = rhead[l]; q; q = q->next) assert(rio_reactors_next(&reactors, (uintptr_t)&rhead[l], &c) == (uintptr_t)q);
            assert(!rio_reactors_next(&reactors, (uintptr_t)&rhead[l], &c));
        }
    }
    // Removing and adding while going through a list: nobody is told twice or skipped.
    memset(&reactors, 0, sizeof(reactors));
    for (uintptr_t i = 1; i <= 10; ++i) rio_reactors_add(&reactors, 1, i, 0);
    RioReactorCursor c = {0}; unsigned seen = 0;
    for (uintptr_t o; (o = rio_reactors_next(&reactors, 1, &c)); ) { seen |= 1u << o; if (o == 4) { rio_reactors_remove(&reactors, 4); rio_reactors_remove(&reactors, 7); rio_reactors_add(&reactors, 1, 11, 0); } }
    assert(seen == (0xffeu & ~(1u << 7)));
    for (uintptr_t i = 20; i < 20 + RIO_REACTORS; ++i) rio_reactors_add(&reactors, 1, i, 0);
    assert(reactors.full && reactors.count == RIO_REACTORS);
}
int main(void) {
    srand(7); rio_name_index_init(&names);
    for (unsigned i = 0; i < 3000; ++i) objects[i].list = -1;
    unsigned found = 0, absent = 0;
    for (unsigned step = 0; step < 400000; ++step) {
        Object *o = &objects[rand() % 3000]; const uintptr_t id = (uintptr_t)o;
        const int what = rand() % 100;
        if (what < 30 && o->list < 0) { name(o); append(rand() % 6, o); rio_name_index_add(&names, (uintptr_t)&head[o->list], id, name_of(id)); }
        else if (what < 45 && o->list >= 0) { detach(o); rio_name_index_remove(&names, id); }
        else if (what < 50) { name(o); rio_name_index_rename(&names, id, name_of(id)); }   // in a list or not
        else if (what == 50 && rand() % 200 == 0) { int l = rand() % 6; while (head[l]) detach(head[l]); rio_name_index_clear(&names, (uintptr_t)&head[l]); }
        else if (what == 51) rio_name_index_remove(&names, 12345);   // unknown object
        char wanted[12]; snprintf(wanted, sizeof(wanted), "%s%d", rand() % 2 ? "Obj" : "", rand() % 760);
        int list = rand() % 6;
        uintptr_t expected = walk(list, wanted);
        assert(rio_name_index_find(&names, (uintptr_t)&head[list], wanted, name_of) == expected);
        if (expected) ++found; else ++absent;
    }
    assert(found > 20000 && absent > 20000 && !names.full);
    // Running out of room is remembered, and never writes outside the table.
    rio_name_index_init(&names);
    for (uintptr_t i = 1; i <= RIO_NAME_ENTRIES; ++i) rio_name_index_add(&names, 1, i * 8, "x");
    assert(!names.full && names.used == RIO_NAME_ENTRIES);
    rio_name_index_add(&names, 1, 8, "x"); assert(!names.full);   // moved, not new
    rio_name_index_add(&names, 1, 1u << 24, "x"); assert(names.full && names.used == RIO_NAME_ENTRIES);
    for (uintptr_t i = 1; i <= RIO_NAME_ENTRIES; ++i) rio_name_index_remove(&names, i * 8);
    assert(!names.used);
    reactors_test();
    printf("Name index: %u found and %u absent lookups match the list walk; renames, moves, clears, a full table and despawn order passed\n", found, absent);
    return 0;
}
