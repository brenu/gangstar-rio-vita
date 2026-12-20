/* Reload cache for plain archive textures (policy in gangstar_texture_hot.h).
 * Frame thread only: the caller (pak-entry open hook) checks the thread. */
#include "gangstar_texture_hot.h"
#include "gangstar_archive_cache.h"
#include "gangstar_heap_usage.h"
#include "gangstar_memory_relief.h"
#include "utils/logger.h"
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <sys/stat.h>
#include <unistd.h>

static RioHotCache hot;
/* Lock: the engine may drop a memory file (and so release a shared buffer) on
 * any thread. Admission and hits stay on the frame thread. */
static pthread_mutex_t hot_lock = PTHREAD_MUTEX_INITIALIZER;
static void (*hot_dispose_original)(void *);   // set once the deleter is hooked
static atomic_uint hot_pinned;                  // fast path for unrelated disposes
static int hot_preloading;   // loading screen: admit on first open
void gangstar_texture_hot_preloading(int on) { hot_preloading = on; }
static int hot_fds[2] = {-1, -1};
static const char *const hot_paths[2] = {
    "ux0:/data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb",
    "ux0:/data/gangstarrio/patch.12136.com.gameloft.android.ANMP.GloftG4HM.obb"
};
static const uint64_t hot_lengths[2] = {UINT64_C(2119380688), UINT64_C(3709754)};

#ifdef __vita__
// The preload admits a burst of entries and must see each one; reloads during
// gameplay only need a recent reading (no malloc-lock walk per texture open).
static size_t heap_used(void) { return hot_preloading ? gangstar_heap_used_exact() : gangstar_heap_used_recent(); }
#else
size_t rio_hot_test_heap_used(void);   // host tests supply the heap reading
static size_t heap_used(void) { return rio_hot_test_heap_used(); }
#endif

static int hot_fd(int archive) {
    if (hot_fds[archive] == -2) return -1;
    if (hot_fds[archive] < 0) {
        int fd = open(hot_paths[archive], O_RDONLY); struct stat st;
        if (fd < 0 || fstat(fd, &st) || (uint64_t)st.st_size != hot_lengths[archive]) {
            if (fd >= 0) close(fd);
            hot_fds[archive] = -2; return -1;
        }
        gangstar_archive_track(fd, hot_paths[archive], O_RDONLY);
        hot_fds[archive] = fd;
    }
    return hot_fds[archive];
}

// One positional read of the whole entry (batched by the archive cache).
static void *read_entry(int archive, uint64_t offset, uint32_t size) {
    int fd = hot_fd(archive);
    if (fd < 0 || offset > hot_lengths[archive] || size > hot_lengths[archive] - offset) return NULL;
    unsigned char *data = malloc(size);
    if (!data) return NULL;
    size_t done = 0;
    while (done < size) {
        ssize_t n = gangstar_archive_pread(fd, data + done, size - done, (off_t)(offset + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { free(data); return NULL; }
        done += (size_t)n;
    }
    return data;
}

// Returns an owned copy of the entry for the engine, or NULL to use the
// normal archive path (first open, ineligible, memory pressure or I/O error).
void *gangstar_texture_hot_get(int archive, uint64_t offset, uint32_t size) {
    if (archive < 0 || archive > 1 || !rio_hot_eligible(size)) return NULL;
    RioHotKey key = {archive, offset, size};
    // A hit only copies: it needs no heap reading or trim (that reading cost a
    // full mallinfo heap walk on some calls; hits averaged 13.7 ms on hardware).
    pthread_mutex_lock(&hot_lock);
    RioHotEntry *entry = rio_hot_find(&hot, key);
    if (entry && hot_dispose_original) {
        void *data = rio_hot_pin(&hot, entry); ++hot.hits; atomic_fetch_add(&hot_pinned, 1);
        pthread_mutex_unlock(&hot_lock);
        return data;
    }
    pthread_mutex_unlock(&hot_lock);
    if (entry) {   // not shared (deleter hook missing): the engine gets its own copy
        void *copy = malloc(size);
        if (!copy) return NULL;
        pthread_mutex_lock(&hot_lock);
        if ((entry = rio_hot_find(&hot, key))) { memcpy(copy, entry->data, size); ++hot.hits; }
        pthread_mutex_unlock(&hot_lock);
        if (!entry) { free(copy); return NULL; }
        return copy;
    }
    size_t used = heap_used();
    pthread_mutex_lock(&hot_lock);
    rio_hot_trim(&hot, RIO_HOT_LIMIT, used);
    int admit = rio_hot_note_open(&hot, key) || hot_preloading;      // first open: native path
    if (admit && used > RIO_HOT_HEAP_WATERMARK - size) { ++hot.refused; admit = 0; }
    pthread_mutex_unlock(&hot_lock);
    if (!admit) return NULL;
    void *data = read_entry(archive, offset, size);
    if (!data) return NULL;
    void *copy = hot_dispose_original ? NULL : malloc(size);
    pthread_mutex_lock(&hot_lock);
    if ((hot_dispose_original || copy) && rio_hot_store(&hot, key, data, used + size)) {
        if (hot_dispose_original) {                          // cache keeps `data`, shared with the engine
            rio_hot_pin(&hot, rio_hot_find(&hot, key)); atomic_fetch_add(&hot_pinned, 1);
            pthread_mutex_unlock(&hot_lock);
            return data;
        }
        memcpy(copy, data, size);
        pthread_mutex_unlock(&hot_lock);
        return copy;                                      // cache keeps `data`
    }
    pthread_mutex_unlock(&hot_lock);
    free(copy);
    return data;                                          // not retained: hand over the read
}

// Hit only: never reads the archive (atlas streaming handles misses off-thread).
void *gangstar_texture_hot_peek(int archive, uint64_t offset, uint32_t size) {
    if (archive < 0 || archive > 1 || !rio_hot_eligible(size)) return NULL;
    RioHotKey key = {archive, offset, size};
    pthread_mutex_lock(&hot_lock);
    RioHotEntry *entry = rio_hot_find(&hot, key);
    if (!entry) {
        pthread_mutex_unlock(&hot_lock);
        size_t used = heap_used();
        pthread_mutex_lock(&hot_lock);
        rio_hot_trim(&hot, RIO_HOT_LIMIT, used); rio_hot_note_open(&hot, key);
        pthread_mutex_unlock(&hot_lock);
        return NULL;
    }
    if (hot_dispose_original) {
        void *data = rio_hot_pin(&hot, entry); ++hot.hits; atomic_fetch_add(&hot_pinned, 1);
        pthread_mutex_unlock(&hot_lock);
        return data;
    }
    pthread_mutex_unlock(&hot_lock);
    void *copy = malloc(size);
    if (!copy) return NULL;
    pthread_mutex_lock(&hot_lock);
    if ((entry = rio_hot_find(&hot, key))) { memcpy(copy, entry->data, size); ++hot.hits; }
    pthread_mutex_unlock(&hot_lock);
    if (!entry) { free(copy); return NULL; }
    return copy;
}

/* The engine's char shared_ptr deleter (sp_counted_impl_p<char>::dispose, a
 * vtable slot): a buffer from a shared hit is unpinned, anything else is deleted
 * by the original as before. */
typedef struct { void *vtable; int use, weak; void *px; } RioSpCountedChar;   // px at +12 on the Vita
_Static_assert(sizeof(void *) != 4 || offsetof(RioSpCountedChar, px) == 12, "boost control block layout");
void gangstar_texture_hot_dispose(void *control) {
    void *data = ((RioSpCountedChar *)control)->px;
    if (data && atomic_load(&hot_pinned)) {
        pthread_mutex_lock(&hot_lock);
        int ours = rio_hot_unpin(&hot, data);
        pthread_mutex_unlock(&hot_lock);
        if (ours) { atomic_fetch_sub(&hot_pinned, 1); return; }
    }
    hot_dispose_original(control);
}
void gangstar_texture_hot_share(void (*original_dispose)(void *)) { hot_dispose_original = original_dispose; }
// A buffer from get/peek the engine never took (its memory file failed).
void gangstar_texture_hot_unuse(void *data) {
    pthread_mutex_lock(&hot_lock);
    int ours = rio_hot_unpin(&hot, data);
    pthread_mutex_unlock(&hot_lock);
    if (ours) atomic_fetch_sub(&hot_pinned, 1); else free(data);
}
// A full entry read elsewhere: keep it for the next reopen. Takes ownership of
// `data` when it returns 1; otherwise the caller still owns it.
int gangstar_texture_hot_offer(int archive, uint64_t offset, uint32_t size, void *data) {
    if (archive < 0 || archive > 1 || !data || !rio_hot_eligible(size)) return 0;
    RioHotKey key = {archive, offset, size};
    size_t used = heap_used();
    pthread_mutex_lock(&hot_lock);
    int stored = 0;
    if (rio_hot_find(&hot, key)) stored = 0;
    else if (used > RIO_HOT_HEAP_WATERMARK - size) ++hot.refused;
    else stored = rio_hot_store(&hot, key, data, used);
    pthread_mutex_unlock(&hot_lock);
    return stored;
}

// Memory relief may run inside a malloc that this file's own lock holder made:
// never wait for the lock here.
size_t gangstar_texture_hot_relieve(size_t bytes) {
    if (pthread_mutex_trylock(&hot_lock)) return 0;
    size_t before = hot.bytes;
    rio_hot_trim(&hot, before > bytes ? before - bytes : 0, 0);
    size_t freed = before - hot.bytes;
    pthread_mutex_unlock(&hot_lock);
    return freed;
}

void gangstar_texture_hot_report(void) {
    size_t used = heap_used(); (void)used;   // l_info may compile out
    pthread_mutex_lock(&hot_lock);
    l_info("RIO_TEXTURE_HOT entries=%u bytes=%u hits=%u admitted=%u evicted=%u refused=%u pinned=%u modified=%u "
        "shared=%d heap_used=%u", hot.count, (unsigned)hot.bytes, hot.hits, hot.admitted, hot.evicted, hot.refused,
        hot.pinned, hot.modified, hot_dispose_original != NULL, (unsigned)used);
    hot.hits = hot.admitted = hot.evicted = hot.refused = hot.modified = 0;
    pthread_mutex_unlock(&hot_lock);
}
