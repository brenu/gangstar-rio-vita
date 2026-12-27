#include "gangstar_audio_probe.h"
#include "gangstar_storage_trace.h"
#include "gangstar_archive_cache.h"
#include "utils/logger.h"
#include <psp2/kernel/sysmem.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#include <malloc.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#endif

static atomic_uint read_position_hits __attribute__((unused)),read_position_fallbacks;
#include "gangstar_read_history.h"
static __attribute__((unused)) uint64_t archive_size_of(int archive);
#if defined(__vita__) && !defined(GANGSTAR_RELEASE_BUILD)
#include <psp2/kernel/clib.h>
/* Diagnostic: recent reads per thread, and every failed or short archive read.
 * Failures go to the USB console first (sceClibPrintf): if the memory card is
 * failing, a port.log write may block or be lost. */
static RioReadHistory read_history;
static atomic_uint read_failures;
static void note_read(int fd, int archive, uint64_t offset, size_t size, ssize_t result, int error, int flags) {
    int thread = sceKernelGetThreadId();
    rio_read_note(&read_history, thread, fd, archive, offset, (uint32_t)size, (int)result, error, flags);
    if (result >= 0 && (size_t)result == size) return;
    if (result >= 0 && (uint64_t)offset + (uint64_t)result >= archive_size_of(archive)) return;   // end of file
    unsigned n = atomic_fetch_add(&read_failures, 1);
    if (n >= 64) return;
    sceClibPrintf("RIO_READ_FAIL n=%u thread=0x%x fd=%d archive=%d offset=%llu size=%u result=%d errno=%d flags=%d\n",
        n, thread, fd, archive, (unsigned long long)offset, (unsigned)size, (int)result, error, flags);
    l_warn("RIO_READ_FAIL n=%u thread=0x%x fd=%d archive=%d offset=%llu size=%u result=%d errno=%d flags=%d",
        n, thread, fd, archive, (unsigned long long)offset, (unsigned)size, (int)result, error, flags);
}
// The calling thread's newest reads, to the USB console and port.log.
void gangstar_read_history_dump(const char *reason) {
    RioReadRecord recent[16];
    int thread = sceKernelGetThreadId();
    unsigned count = rio_read_recent(&read_history, thread, recent, 16);
    sceClibPrintf("RIO_READ_HISTORY reason=%s thread=0x%x reads=%u failures=%u\n", reason, thread, count,
        atomic_load(&read_failures));
    l_warn("RIO_READ_HISTORY reason=%s thread=0x%x reads=%u failures=%u", reason, thread, count,
        atomic_load(&read_failures));
    for (unsigned i = 0; i < count; ++i) {
        const RioReadRecord *r = &recent[i];
        sceClibPrintf("RIO_READ_HISTORY_ENTRY back=%u seq=%u fd=%d archive=%d offset=%u size=%u result=%d errno=%d flags=%d\n",
            i, r->sequence, r->fd, r->archive, r->offset, r->size, r->result, r->error, r->flags);
        l_warn("RIO_READ_HISTORY_ENTRY back=%u seq=%u fd=%d archive=%d offset=%u size=%u result=%d errno=%d flags=%d",
            i, r->sequence, r->fd, r->archive, r->offset, r->size, r->result, r->error, r->flags);
    }
}
#define NOTE_READ(fd, archive, offset, size, result, error, flags) note_read(fd, archive, offset, size, result, error, flags)
#else
#define NOTE_READ(fd, archive, offset, size, result, error, flags) ((void)0)
#endif
static atomic_int trace_thread;
static unsigned trace_frame;
static GangstarArchiveFrame frame_stats;
GangstarArchiveFrame gangstar_archive_frame_stats(void) { return frame_stats; }
static uint64_t trace_clock(void) {
#ifdef GANGSTAR_RELEASE_BUILD
    return 0;
#endif
#ifdef __vita__
    return sceKernelGetProcessTimeWide();
#else
    return 0;
#endif
}
static int trace_main(void) {
#ifdef GANGSTAR_RELEASE_BUILD
    return 0;
#endif
#ifdef __vita__
    return atomic_load_explicit(&trace_thread, memory_order_relaxed) == sceKernelGetThreadId();
#else
    return 0;
#endif
}
// The frame thread, in every build type: its reads take priority over workers'.
static pthread_t frame_pthread;
static atomic_int frame_pthread_set;
static int is_frame_thread(void) {
    return atomic_load_explicit(&frame_pthread_set, memory_order_acquire) &&
        pthread_equal(frame_pthread, pthread_self());
}
int gangstar_archive_frame_thread(void) { return is_frame_thread(); }
void gangstar_archive_frame(unsigned frame) {
#ifdef __vita__
    atomic_store_explicit(&trace_thread, sceKernelGetThreadId(), memory_order_relaxed);
#else
    (void)trace_thread;
#endif
    if (!atomic_load_explicit(&frame_pthread_set, memory_order_relaxed)) {
        frame_pthread = pthread_self();
        atomic_store_explicit(&frame_pthread_set, 1, memory_order_release);
    }
    trace_frame = frame;
    frame_stats = (GangstarArchiveFrame){0};
}
static int trace_audio(void) {
#ifdef GANGSTAR_RELEASE_BUILD
    return 0;
#endif
#ifdef __vita__
    return rio_audio_scope_active();
#else
    return 0;
#endif
}
static void trace_audio_phase(unsigned phase, uint64_t elapsed) {
#ifdef __vita__
    rio_audio_phase(phase, elapsed);
#else
    (void)phase; (void)elapsed;
#endif
}
struct BackingContext {
    int fd, tracing, archive, audio;
    uint64_t disk_bytes, disk_us, first_fill, last_fill;
    unsigned disk_calls;
};
static struct ReadTrace {
    unsigned frame;
    int archive;
    uint64_t offset, requested, returned, elapsed, disk_bytes, disk_us, first_fill, last_fill;
    unsigned disk_calls;
} traces[64];
static unsigned trace_count, trace_dropped;
// Main-thread-only ring; defer log writes until the normal reporting point.
static void trace_read(struct BackingContext *context, int archive, off_t offset,
    size_t requested, ssize_t returned, uint64_t started) {
    if (!context->tracing) return;
    uint64_t elapsed = trace_clock() - started;
    // Include every request, even those below the detailed trace cutoff.
    ++frame_stats.calls;
    frame_stats.requested += requested;
    frame_stats.returned += returned > 0 ? (uint64_t)returned : 0;
    frame_stats.elapsed_us += elapsed;
    frame_stats.disk_bytes += context->disk_bytes;
    frame_stats.disk_us += context->disk_us;
    frame_stats.disk_calls += context->disk_calls;
    if (elapsed < 10000) return;
    if (trace_count == 64) { ++trace_dropped; return; }
    traces[trace_count++] = (struct ReadTrace){trace_frame, archive, (uint64_t)offset,
        requested, returned > 0 ? (uint64_t)returned : 0, elapsed,
        context->disk_bytes, context->disk_us, context->first_fill, context->last_fill,
        context->disk_calls};
}

static RioArchiveCache cache;
static atomic_int enabled;
static atomic_uint active_demand;
int gangstar_archive_demand_busy(void) {return atomic_load(&active_demand)!=0;}
static const uint64_t archive_sizes[] = {UINT64_C(2119380688), UINT64_C(3709754)};
static __attribute__((unused)) uint64_t archive_size_of(int archive) { return archive_sizes[archive & 1]; }
static const char *archive_paths[] = {
    "ux0:/data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb",
    "ux0:/data/gangstarrio/patch.12136.com.gameloft.android.ANMP.GloftG4HM.obb"
};
// Vita newlib has 256 logical descriptors; many can share one kernel handle.
enum { MAX_HANDLES = 256 };
static int shared_roots[2]={-1,-1};
static atomic_uint shared_root_count,shared_readers,shared_peak;
static pthread_mutex_t root_lock=PTHREAD_MUTEX_INITIALIZER;
#ifdef GANGSTAR_STORAGE_TRACE
// Diagnostic only: the storage trace measures lock waits, so it keeps the old
// serialization. Normal builds read without a lock (see physical_pread).
static pthread_mutex_t physical_lock[2]={PTHREAD_MUTEX_INITIALIZER,PTHREAD_MUTEX_INITIALIZER};
#endif
static struct Handle {
    int fd, archive, closing, shared;
    unsigned references;
    FILE *stream;
    off_t known_offset;
    int offset_valid,exposed,dirty;
    pthread_mutex_t position;
} handles[MAX_HANDLES];
static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t table_changed = PTHREAD_COND_INITIALIZER;
static atomic_uint virtual_advances __attribute__((unused)),cursor_syncs,cursor_sync_errors;
static atomic_uint position_hits,position_fallbacks,position_exposures;

void gangstar_archive_init(void) {
#ifdef GANGSTAR_DISABLE_ARCHIVE_CACHE
    l_info("Gangstar shared archive cache disabled");
    return;
#endif
    // Separate kernel allocation leaves the game's malloc arena budget intact.
    unsigned blocks=RIO_CACHE_BLOCKS;
#ifdef __vita__
    SceKernelFreeMemorySizeInfo before={.size=sizeof(before)};
    int memory_info=sceKernelGetFreeMemorySize(&before);
    /* Keep at least 32 MiB of reported user memory for later kernel/heap
       allocations. Allocation can still fail due to fragmentation. */
    if(memory_info<0)blocks=16*1024/RIO_CACHE_BLOCK_KIB;
    while(blocks>16*1024/RIO_CACHE_BLOCK_KIB && memory_info>=0 &&
        before.size_user<(int)(blocks*RIO_CACHE_BLOCK_SIZE+32*1024*1024))
        blocks/=2;
#endif
    void *memory=NULL;
    SceUID block=-1;
    for(;;) {
        block=sceKernelAllocMemBlock("Rio archive cache",SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
            blocks*RIO_CACHE_BLOCK_SIZE,NULL);
        if(block>=0 && sceKernelGetMemBlockBase(block,&memory)>=0)break;
        if(block>=0)sceKernelFreeMemBlock(block);
        if(blocks>16*1024/RIO_CACHE_BLOCK_KIB) { blocks/=2;continue; }
        l_warn("Gangstar archive cache unavailable; using original I/O");return;
    }
    if (rio_archive_cache_init_blocks(&cache,memory,blocks)) {
        sceKernelFreeMemBlock(block); return;
    }
    // Pedestrian animation packs (anim_ingame_female.bdae, anim_ingame_male.bdae:
    // adjacent entries of the main OBB). Every pedestrian spawn re-reads ~16 KB
    // animation blocks from them; district loads used to evict those blocks, so
    // each spawn paid one or two 20-60 ms storage reads on the frame thread.
    rio_archive_cache_protect(&cache, 0, UINT64_C(919706398), UINT64_C(964450762), RIO_CACHE_PROTECT_BLOCKS);
#ifdef __vita__
    SceKernelFreeMemorySizeInfo after={.size=sizeof(after)};
    int after_info=sceKernelGetFreeMemorySize(&after);
    l_info("RIO_CACHE_MEMORY requested_mib=%u actual_mib=%u user_free_before=%d user_free_after=%d",
        RIO_CACHE_MIB,(unsigned)(blocks*RIO_CACHE_BLOCK_SIZE/(1024*1024)),
        memory_info<0?-1:before.size_user,after_info<0?-1:after.size_user);
#endif
    unsigned initialized = 0;
    for (; initialized < MAX_HANDLES; ++initialized) {
        handles[initialized].fd = -1;
        if (pthread_mutex_init(&handles[initialized].position, NULL)) break;
    }
    if (initialized != MAX_HANDLES) {
        while (initialized) pthread_mutex_destroy(&handles[--initialized].position);
        pthread_cond_destroy(&cache.changed);
        pthread_mutex_destroy(&cache.lock); sceKernelFreeMemBlock(block); return;
    }
    enabled = 1;
    l_info("Gangstar shared archive cache: %u MiB, %u x %u KiB, stdio and descriptor reads",
        (unsigned)(cache.block_count * RIO_CACHE_BLOCK_SIZE / (1024 * 1024)),
        cache.block_count, (unsigned)(RIO_CACHE_BLOCK_SIZE / 1024));
}

// Caller holds table_lock.
static int tracked_locked(int fd) {
    for (unsigned i = 0; i < MAX_HANDLES; ++i) if (handles[i].fd == fd) return 1;
    return 0;
}
// Caller holds table_lock.
static void track_locked(int fd, int archive) {
    if (tracked_locked(fd)) return;
    for (unsigned i = 0; i < MAX_HANDLES; ++i) if (handles[i].fd == -1) {
        handles[i].archive = archive;
        handles[i].closing = 0;
        handles[i].shared = 0;
        handles[i].references = 0;
        handles[i].stream = NULL;
        handles[i].offset_valid=handles[i].exposed=handles[i].dirty=0;
        handles[i].known_offset=0;
        handles[i].fd = fd;
        break; // table full: retain normal I/O for that descriptor
    }
}
static atomic_uint track_fstats;   // size checks that reached the kernel
void gangstar_archive_track(int fd, const char *path, int flags) {
    if (!enabled || fd < 0 || (flags & O_ACCMODE) != O_RDONLY || strncmp(path, "ux0:", 4)) return;
    path += 4;
    if (*path == '/') ++path;
    int archive = -1;
    if (!strcmp(path, "data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb")) archive = 0;
    if (!strcmp(path, "data/gangstarrio/patch.12136.com.gameloft.android.ANMP.GloftG4HM.obb")) archive = 1;
    if (archive < 0) return;
    // A descriptor already in the table was verified when it was added. fstat is a
    // kernel call that queues behind other threads' reads (37-91 ms on hardware).
    pthread_mutex_lock(&table_lock);
    int known = tracked_locked(fd);
    pthread_mutex_unlock(&table_lock);
    if (known) return;
    struct stat st;
    atomic_fetch_add_explicit(&track_fstats, 1, memory_order_relaxed);
    if (fstat(fd, &st) || (uint64_t)st.st_size != archive_sizes[archive]) return;
    pthread_mutex_lock(&table_lock);
    track_locked(fd, archive);
    pthread_mutex_unlock(&table_lock);
}

// stat() of an archive path: the OBBs are read-only, so the first successful
// stat is reused. Returns -2 for other paths (the caller does a normal stat).
static pthread_mutex_t stat_lock = PTHREAD_MUTEX_INITIALIZER;
static struct stat archive_stat[2];
static int archive_stat_valid[2];
static atomic_uint stat_hits, stat_misses;
int gangstar_archive_stat(const char *path, struct stat *out) {
    if (!enabled || !path) return -2;
    int archive = -1;
    for (unsigned i = 0; i < 2; ++i) if (!strcmp(path, archive_paths[i])) archive = (int)i;
    if (archive < 0) return -2;
    pthread_mutex_lock(&stat_lock);
    if (!archive_stat_valid[archive]) {
        struct stat st;
        if (stat(path, &st) || (uint64_t)st.st_size != archive_sizes[archive]) {
            pthread_mutex_unlock(&stat_lock);
            return -2;   // unexpected: let the caller report the real result
        }
        archive_stat[archive] = st; archive_stat_valid[archive] = 1;
        atomic_fetch_add_explicit(&stat_misses, 1, memory_order_relaxed);
    } else atomic_fetch_add_explicit(&stat_hits, 1, memory_order_relaxed);
    *out = archive_stat[archive];
    pthread_mutex_unlock(&stat_lock);
    return 0;
}

static struct Handle *acquire(int fd) {
    if (!enabled || fd < 0) return NULL;
    struct Handle *h = NULL;
    pthread_mutex_lock(&table_lock);
    for (unsigned i = 0; i < MAX_HANDLES; ++i)
        if (handles[i].fd == fd && !handles[i].closing) {
            h = &handles[i]; ++h->references; break;
        }
    pthread_mutex_unlock(&table_lock);
    if (h) pthread_mutex_lock(&h->position);
    return h;
}

static void release(struct Handle *h) {
    pthread_mutex_unlock(&h->position);
    pthread_mutex_lock(&table_lock);
    if (!--h->references && h->closing) pthread_cond_broadcast(&table_changed);
    pthread_mutex_unlock(&table_lock);
}

int gangstar_archive_open_shared(const char *path) {
    if(!enabled)return -2;
    int archive=-1;
    for(unsigned i=0;i<2;++i)if(!strcmp(path,archive_paths[i]))archive=(int)i;
    if(archive<0)return -2;
    pthread_mutex_lock(&root_lock);
    if(shared_roots[archive]<0) {
        int root=open(path,O_RDONLY);struct stat st;
        if(root>=0 && (!fstat(root,&st) && (uint64_t)st.st_size==archive_sizes[archive]))
            {shared_roots[archive]=root;atomic_fetch_add(&shared_root_count,1);}
        else if(root>=0){close(root);errno=EINVAL;}
    }
    int fd=shared_roots[archive]<0?-1:dup(shared_roots[archive]);
    int error=errno;
    pthread_mutex_unlock(&root_lock);
    if(fd<0){errno=error;return -1;}
    // The root's size was checked when it was opened; a dup needs no fstat.
    pthread_mutex_lock(&table_lock);
    track_locked(fd,archive);
    pthread_mutex_unlock(&table_lock);
    struct Handle *h=acquire(fd);
    if(!h){close(fd);errno=EMFILE;return -1;}
    h->shared=1;h->known_offset=0;h->offset_valid=1;
    unsigned live=atomic_fetch_add(&shared_readers,1)+1,peak=atomic_load(&shared_peak);
    while(live>peak && !atomic_compare_exchange_weak(&shared_peak,&peak,live)){}
    release(h);
    return fd;
}

/* Archive reads need no lock: Vita pread is one sceIoPread with an explicit
 * offset (no shared cursor; vitasdk libc pread calls sceIoPread directly, so the
 * "pread may emulate seek/read/restore" concern behind the lock added in
 * 9d08d3e does not apply), and the OBBs are never written. A lock here used
 * to make the frame thread's 16 KB read wait behind a worker's 1.4 MB read
 * (48 ms waits on hardware). Workers still read in pieces and step aside while
 * the frame thread is reading, so a large worker request never sits ahead of
 * it in the storage queue. */
#ifndef RIO_WORKER_READ_PIECE
#define RIO_WORKER_READ_PIECE (64 * 1024)
#endif
#ifndef RIO_WORKER_YIELD_LIMIT
#define RIO_WORKER_YIELD_LIMIT 200   // x 100 us: never starve a worker for more than ~20 ms
#endif
static atomic_uint frame_reading[2];
static atomic_uint worker_pieces, worker_yields;
static void worker_yield(void) {
#ifdef __vita__
    sceKernelDelayThread(100);
#else
    usleep(100);
#endif
}
static ssize_t physical_pread(int archive, int fd, void *buffer, size_t size, uint64_t offset, int frame) {
    if (frame) {
        atomic_fetch_add_explicit(&frame_reading[archive], 1, memory_order_relaxed);
        ssize_t result = pread(fd, buffer, size, (off_t)offset);
        int saved = errno;
        atomic_fetch_sub_explicit(&frame_reading[archive], 1, memory_order_relaxed);
        errno = saved;
        return result;
    }
    size_t done = 0;
    while (done < size) {
        for (unsigned waits = 0; waits < RIO_WORKER_YIELD_LIMIT &&
            atomic_load_explicit(&frame_reading[archive], memory_order_relaxed); ++waits) {
            atomic_fetch_add_explicit(&worker_yields, 1, memory_order_relaxed);
            worker_yield();
        }
        size_t piece = size - done < RIO_WORKER_READ_PIECE ? size - done : RIO_WORKER_READ_PIECE;
        ssize_t result = pread(fd, (char *)buffer + done, piece, (off_t)(offset + done));
        atomic_fetch_add_explicit(&worker_pieces, 1, memory_order_relaxed);
        if (result < 0) {
            if (done) break;          // report the bytes already read; the caller retries the rest
            return -1;
        }
        done += (size_t)result;
        if ((size_t)result < piece) break;   // end of file
    }
    return (ssize_t)done;
}
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
uint64_t rio_main_read_us, rio_main_read_first; unsigned rio_main_read_bytes;
#endif
static ssize_t backing_read(void *context, void *buffer, size_t size, uint64_t offset) {
    struct BackingContext *io = context;
    if (offset > INT32_MAX) { errno = EOVERFLOW; return -1; }
    uint64_t started = (io->tracing || io->audio) ? trace_clock() : 0;
    ssize_t result;
#ifdef GANGSTAR_STORAGE_TRACE
    struct RioStorageSample storage=rio_storage_begin();
    pthread_mutex_lock(&physical_lock[io->archive]);
    rio_storage_locked(&storage);
    result = pread(io->fd, buffer, size, (off_t)offset);
    int saved_errno = errno;
    pthread_mutex_unlock(&physical_lock[io->archive]);
    rio_storage_end(storage,(unsigned)io->archive,offset,size,(int)result);
#else
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
    const uint64_t read_began = is_frame_thread() ? sceKernelGetProcessTimeWide() : 0;
#endif
    result = physical_pread(io->archive, io->fd, buffer, size, offset, is_frame_thread());
    int saved_errno = errno;
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
    if (read_began) { rio_main_read_us += sceKernelGetProcessTimeWide() - read_began; rio_main_read_bytes += size; if (!rio_main_read_first) rio_main_read_first = offset; }
#endif
#endif
    if (io->tracing || io->audio) {
        uint64_t elapsed=trace_clock()-started;
        if(io->audio)trace_audio_phase(RIO_AUDIO_DISK,elapsed);
        io->disk_us += elapsed;
        if (!io->disk_calls++) io->first_fill = offset;
        io->last_fill = offset;
        if (result > 0) io->disk_bytes += result;
    }
    errno = saved_errno;
    return result;
}

ssize_t gangstar_archive_read(int fd, void *buffer, size_t size) {
    struct BackingContext context = {.fd = fd, .tracing = trace_main(), .audio = trace_audio()};
    uint64_t started = (context.tracing || context.audio) ? trace_clock() : 0;
    struct Handle *h = acquire(fd);
    if (!h) return read(fd, buffer, size);
    context.archive = h->archive;
    atomic_fetch_add(&active_demand, 1);
    uint64_t query_started=context.audio?trace_clock():0;
    off_t offset;
    int position_cached = h->shared;
    if(h->shared)offset=h->known_offset;else
#if defined(GANGSTAR_ARCHIVE_READ_POSITION_CACHE) || defined(GANGSTAR_ARCHIVE_VIRTUAL_CURSOR)
    if(h->stream && h->offset_valid && !h->exposed) {
        offset=h->known_offset; position_cached=1;
        atomic_fetch_add(&read_position_hits,1);
    } else
#endif
    {
        offset=lseek(fd,0,SEEK_CUR);
        atomic_fetch_add(&read_position_fallbacks,1);
    }
    if(context.audio)trace_audio_phase(RIO_AUDIO_POSITION_QUERY,trace_clock()-query_started);
    h->offset_valid=offset>=0;h->known_offset=offset;
    ssize_t result = -1;
    if (offset >= 0) {
        result = rio_archive_cache_read(&cache, h->archive, archive_sizes[h->archive],
            buffer, size, (uint64_t)offset, backing_read, &context);
        if(result>0) {
            uint64_t set_started=context.audio?trace_clock():0;
            off_t advanced;
            if(h->shared)advanced=offset+result;else
#ifdef GANGSTAR_ARCHIVE_VIRTUAL_CURSOR
            if(h->stream && !h->exposed) {
                advanced=offset+result; h->dirty=1;
                atomic_fetch_add(&virtual_advances,1);
            } else
#endif
                advanced=lseek(fd,offset+result,SEEK_SET);
            if(context.audio)trace_audio_phase(RIO_AUDIO_POSITION_SET,trace_clock()-set_started);
            h->offset_valid=advanced>=0;h->known_offset=advanced;
            if(advanced<0)result=-1;
        }
    }
    int archive = h->archive;
    int read_flags = (h->shared ? RIO_READ_SHARED : 0) | (position_cached ? RIO_READ_CACHED_POS : 0) |
        (h->dirty ? RIO_READ_DEFERRED : 0);
    (void)read_flags;
    atomic_fetch_sub(&active_demand, 1);
    release(h);
    int saved_errno = errno;
    NOTE_READ(fd, archive, (uint64_t)offset, size, result, saved_errno, read_flags);
    if(context.audio)trace_audio_phase(RIO_AUDIO_CACHE,trace_clock()-started);
    trace_read(&context, archive, offset, size, result, started);
    errno = saved_errno;
    return result;
}

ssize_t gangstar_archive_pread(int fd, void *buffer, size_t size, off_t offset) {
    struct BackingContext context = {.fd = fd, .tracing = trace_main(), .audio = trace_audio()};
    uint64_t started = (context.tracing || context.audio) ? trace_clock() : 0;
    struct Handle *h = acquire(fd);
    if (!h) return pread(fd, buffer, size, offset);
    context.archive = h->archive;
    atomic_fetch_add(&active_demand, 1);
    ssize_t result;
    if (offset < 0) { errno = EINVAL; result = -1; }
    else result = rio_archive_cache_read(&cache, h->archive, archive_sizes[h->archive],
        buffer, size, (uint64_t)offset, backing_read, &context);
    int archive = h->archive;
    atomic_fetch_sub(&active_demand, 1);
    release(h);
    int saved_errno = errno;
    NOTE_READ(fd, archive, (uint64_t)(offset < 0 ? 0 : offset), size, result, saved_errno, RIO_READ_PREAD);
    if(context.audio)trace_audio_phase(RIO_AUDIO_CACHE,trace_clock()-started);
    trace_read(&context, archive, offset, size, result, started);
    errno = saved_errno;
    return result;
}

off_t gangstar_archive_seek(int fd, off_t offset, int whence) {
    struct Handle *h = acquire(fd);
    if(h && h->shared) {
        int64_t base=whence==SEEK_SET?0:whence==SEEK_CUR?h->known_offset:
            whence==SEEK_END?(int64_t)archive_sizes[h->archive]:-1;
        int64_t target=base+(int64_t)offset;
        if(base<0 || target<0 || target>INT32_MAX) {release(h);errno=EINVAL;return -1;}
        h->known_offset=(off_t)target;h->offset_valid=1;
        release(h);return (off_t)target;
    }
    /* Deferred read advances must never be replaced by a stale kernel query,
       including when the independent tell-query shortcut is disabled. */
    if(h && h->dirty && whence==SEEK_CUR) {
        if(offset==0) { off_t result=h->known_offset;release(h);return result; }
        if(offset<INT32_MIN || offset>INT32_MAX) { release(h);errno=EINVAL;return -1; }
        int64_t target=(int64_t)h->known_offset+offset;
        if(target<0 || target>INT32_MAX) { release(h);errno=EINVAL;return -1; }
        offset=(off_t)target;whence=SEEK_SET;
    }
#ifdef GANGSTAR_ARCHIVE_POSITION_CACHE
    if(h && h->stream && offset==0 && whence==SEEK_CUR) {
        if(h->offset_valid && !h->exposed) {
            off_t result=h->known_offset;
            atomic_fetch_add(&position_hits,1);release(h);return result;
        }
        atomic_fetch_add(&position_fallbacks,1);
    }
#endif
    off_t result = lseek(fd, offset, whence);
    if(h) {
        if(result>=0) { h->offset_valid=1;h->known_offset=result;h->dirty=0; }
        else if(!h->dirty)h->offset_valid=0;
        release(h);
    }
    return result;
}
int gangstar_archive_expose(int fd) {
    struct Handle *h=acquire(fd);
    if(h) {
        if(h->shared) {h->exposed=1;release(h);return 0;}
        if(h->dirty) {
            if(lseek(fd,h->known_offset,SEEK_SET)<0) {
                int error=errno;atomic_fetch_add(&cursor_sync_errors,1);
                release(h);errno=error;return -1;
            }
            h->dirty=0;atomic_fetch_add(&cursor_syncs,1);
        }
        if(!h->exposed)atomic_fetch_add(&position_exposures,1);
        h->exposed=1;release(h);
    }
    return 0;
}

static int close_handle(int fd, int close_fd) {
    if (!enabled || fd < 0) return close_fd ? close(fd) : 0;
    pthread_mutex_lock(&table_lock);
    for (unsigned i = 0; i < MAX_HANDLES; ++i) if (handles[i].fd == fd) {
        struct Handle *h = &handles[i];
        h->closing = 1;
        while (h->references) pthread_cond_wait(&table_changed, &table_lock);
        int result = close_fd ? close(fd) : 0;
        if (!result) { if(h->shared)atomic_fetch_sub(&shared_readers,1);h->shared=0;h->fd = -1;h->stream = NULL; }
        h->closing = 0;
        pthread_mutex_unlock(&table_lock);
        return result;
    }
    pthread_mutex_unlock(&table_lock);
    return close_fd ? close(fd) : 0;
}

int gangstar_archive_close(int fd) { return close_handle(fd, 1); }
void gangstar_archive_forget(int fd) { (void)close_handle(fd, 0); }

struct ArchiveStream { FILE *original; int fd; };
static ssize_t stream_read(void *context, char *buffer, size_t count) {
    return gangstar_archive_read(((struct ArchiveStream *)context)->fd, buffer, count);
}
#ifdef __LARGE64_FILES
typedef _off64_t ArchiveOffset;
#else
typedef off_t ArchiveOffset;
#endif
static int stream_seek(void *context, ArchiveOffset *offset, int whence) {
    if (*offset < INT32_MIN || *offset > INT32_MAX) { errno = EOVERFLOW; return -1; }
    off_t result = gangstar_archive_seek(((struct ArchiveStream *)context)->fd, (off_t)*offset, whence);
    if (result < 0) return -1;
    *offset = result;
    return 0;
}
static int stream_close(void *context) {
    struct ArchiveStream *cookie = context;
    gangstar_archive_forget(cookie->fd);
    int result = fclose(cookie->original);
    free(cookie);
    return result;
}
FILE *gangstar_archive_stream(FILE *original, const char *path, const char *mode) {
    if (!original || !enabled || mode[0] != 'r' || strchr(mode, '+')) return original;
    int fd = fileno(original);
    if (path) gangstar_archive_track(fd, path, O_RDONLY);
    struct Handle *handle = acquire(fd);
    if (!handle) return original;
    if (handle->stream) { release(handle); return original; }
    int shared=handle->shared;
    release(handle);
    struct ArchiveStream *cookie = malloc(sizeof(*cookie));
    if (!cookie) { gangstar_archive_forget(fd); if(shared){int error=errno;fclose(original);errno=error;return NULL;}return original; }
    *cookie = (struct ArchiveStream){original, fd};
    cookie_io_functions_t functions = {.read = stream_read, .seek = stream_seek, .close = stream_close};
    FILE *stream = fopencookie(cookie, mode, functions);
    if (!stream) { int error=errno;free(cookie);gangstar_archive_forget(fd);if(shared){fclose(original);errno=error;return NULL;}return original; }
    pthread_mutex_lock(&table_lock);
    for (unsigned i = 0; i < MAX_HANDLES; ++i)
        if (handles[i].fd == fd) { handles[i].stream = stream; break; }
    pthread_mutex_unlock(&table_lock);
    return stream;
}
/* Reuse of closed OBB streams. newlib's fclose holds the global stdio lock
 * for the whole close and frees the stream's buffer; on hardware a guest
 * fclose averaged 0.6 ms with waits up to 166 ms (29 Nov 2026), ~8 of them per
 * pedestrian spawn. A closed shared OBB stream is instead kept, with its
 * descriptor and buffer, and handed to the next open of the same archive after
 * a rewind (position 0, EOF/error and buffered data cleared). */
#ifndef RIO_STREAM_POOL
#define RIO_STREAM_POOL 16
#endif
static struct { FILE *stream; int archive; } stream_pool[RIO_STREAM_POOL];
static unsigned stream_pool_count;
static pthread_mutex_t stream_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint pool_reused, pool_kept, pool_full;
FILE *gangstar_archive_pool_take(const char *path) {
    if (!enabled || !path) return NULL;
    int archive = -1;
    for (unsigned i = 0; i < 2; ++i) if (!strcmp(path, archive_paths[i])) archive = (int)i;
    if (archive < 0) return NULL;
    FILE *stream = NULL;
    pthread_mutex_lock(&stream_pool_lock);
    for (unsigned i = stream_pool_count; i-- > 0;)
        if (stream_pool[i].archive == archive) {
            stream = stream_pool[i].stream;
            stream_pool[i] = stream_pool[--stream_pool_count];
            break;
        }
    pthread_mutex_unlock(&stream_pool_lock);
    if (!stream) return NULL;
    rewind(stream);
    atomic_fetch_add_explicit(&pool_reused, 1, memory_order_relaxed);
    return stream;
}
int gangstar_archive_pool_put(FILE *stream) {
    if (!enabled || !stream) return 0;
    int archive = -1;
    pthread_mutex_lock(&table_lock);
    for (unsigned i = 0; i < MAX_HANDLES; ++i)
        if (handles[i].fd >= 0 && handles[i].stream == stream && handles[i].shared && !handles[i].closing) {
            archive = handles[i].archive; break;
        }
    pthread_mutex_unlock(&table_lock);
    if (archive < 0) return 0;
    pthread_mutex_lock(&stream_pool_lock);
    int kept = stream_pool_count < RIO_STREAM_POOL;
    if (kept) stream_pool[stream_pool_count++] = (__typeof__(stream_pool[0])){stream, archive};
    pthread_mutex_unlock(&stream_pool_lock);
    atomic_fetch_add_explicit(kept ? &pool_kept : &pool_full, 1, memory_order_relaxed);
    return kept;
}

FILE *gangstar_archive_fdopen(int fd, const char *mode) {
    if(gangstar_archive_expose(fd)<0)return NULL;
    return gangstar_archive_stream(fdopen(fd, mode), NULL, mode);
}
int gangstar_archive_fileno(FILE *stream) {
    int fd = -1;
    if (enabled) {
        pthread_mutex_lock(&table_lock);
        for (unsigned i = 0; i < MAX_HANDLES; ++i)
            if (handles[i].fd >= 0 && handles[i].stream == stream) { fd = handles[i].fd; break; }
        pthread_mutex_unlock(&table_lock);
    }
    if(fd>=0) { if(gangstar_archive_expose(fd)<0)return -1;return fd; }
    return fileno(stream);
}

static struct { uint64_t worst[5], total[5]; unsigned calls, slow; } open_timing;
static pthread_mutex_t open_timing_lock = PTHREAD_MUTEX_INITIALIZER;
void gangstar_archive_note_open(const uint64_t stage_us[5]) {
    uint64_t sum = 0;
    for (unsigned i = 0; i < 5; ++i) sum += stage_us[i];
    pthread_mutex_lock(&open_timing_lock);
    ++open_timing.calls;
    if (sum >= 5000) ++open_timing.slow;
    for (unsigned i = 0; i < 5; ++i) {
        open_timing.total[i] += stage_us[i];
        if (stage_us[i] > open_timing.worst[i]) open_timing.worst[i] = stage_us[i];
    }
    pthread_mutex_unlock(&open_timing_lock);
}
// Loads listed main-OBB blocks (KiB offsets, ascending) into the protected
// cache range on the loading screen, so the first spawn of each pedestrian
// animation no longer reads the memory card on the frame thread.
// Contiguous blocks are read together, at most 256 KiB per physical read.
void gangstar_archive_warm_protected(const uint32_t *kib, unsigned count) {
    if (!cache.block_count || !count) return;
    uint64_t began = trace_clock();
    int fd = open(archive_paths[0], O_RDONLY);
    if (fd < 0) { l_warn("RIO_ANIM_WARM open failed"); return; }
    unsigned char *buffer = malloc(256u * 1024u);
    if (!buffer) { close(fd); return; }
    struct BackingContext context = {.fd = fd, .archive = 0, .tracing = 1};
    unsigned blocks = 0, reads = 0, failed = 0;
    for (unsigned i = 0; i < count;) {
        uint64_t start = (uint64_t)kib[i] * 1024u / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE, end = start;
        while (i < count) {
            uint64_t block = (uint64_t)kib[i] * 1024u / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE;
            if (block < start || block > end || block + RIO_CACHE_BLOCK_SIZE - start > 256u * 1024u) break;
            if (block == end) { end += RIO_CACHE_BLOCK_SIZE; ++blocks; }
            ++i;
        }
        if (end == start) { ++i; continue; }   // out of order entry: skip
        if (end > archive_sizes[0]) end = archive_sizes[0];
        ssize_t n = rio_archive_cache_read(&cache, 0, archive_sizes[0], buffer, (size_t)(end - start),
            start, backing_read, &context);
        ++reads; failed += n != (ssize_t)(end - start);
    }
    free(buffer); close(fd);
    (void)began; (void)blocks; (void)reads; (void)failed;
    l_info("RIO_ANIM_WARM listed=%u blocks=%u reads=%u failed=%u disk_bytes=%llu elapsed_us=%llu",
        count, blocks, reads, failed, (unsigned long long)context.disk_bytes,
        (unsigned long long)(trace_clock() - began));
}
void gangstar_archive_warm_entries(const uint32_t (*entries)[2], unsigned count) {
    if (!cache.block_count) return;
    for (unsigned e = 0; e < count; ++e) {
        // The OBB streams read ahead one block (see fopen_soloader), so loading an entry also touches the block after it.
        uint64_t begin = entries[e][0], end = begin + entries[e][1] + RIO_CACHE_BLOCK_SIZE;
        if (!rio_archive_cache_protect_extra(&cache, begin, end)) { l_warn("RIO_MODEL_WARM no protect slot"); return; }
        uint32_t kib[64]; unsigned n = 0;
        for (uint64_t block = begin / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE; block < end && n < 64;
             block += RIO_CACHE_BLOCK_SIZE)
            kib[n++] = (uint32_t)(block / 1024u);
        gangstar_archive_warm_protected(kib, n);
    }
}
void gangstar_archive_open_report(void) {
    pthread_mutex_lock(&open_timing_lock);
    __typeof__(open_timing) t = open_timing;
    memset(&open_timing, 0, sizeof(open_timing));
    pthread_mutex_unlock(&open_timing_lock);
    if (!t.calls) return;
    l_info("RIO_OBB_OPEN calls=%u slow=%u shared_us=%llu/%llu fdopen_us=%llu/%llu stream_us=%llu/%llu "
        "buffer_us=%llu/%llu other_us=%llu/%llu (total/worst)", t.calls, t.slow,
        (unsigned long long)t.total[0], (unsigned long long)t.worst[0],
        (unsigned long long)t.total[1], (unsigned long long)t.worst[1],
        (unsigned long long)t.total[2], (unsigned long long)t.worst[2],
        (unsigned long long)t.total[3], (unsigned long long)t.worst[3],
        (unsigned long long)t.total[4], (unsigned long long)t.worst[4]);
}

void gangstar_archive_report(void) {
    if (!enabled) return;
    l_info("RIO_ARCHIVE_SHARED physical_roots=%u readers=%u peak_readers=%u",
        atomic_load(&shared_root_count),atomic_load(&shared_readers),atomic_load(&shared_peak));
    l_info("RIO_ARCHIVE_LOOKUP stat_cached=%u stat_physical=%u track_fstat=%u",
        atomic_exchange(&stat_hits,0),atomic_exchange(&stat_misses,0),atomic_exchange(&track_fstats,0));
    l_info("RIO_STREAM_POOL reused=%u kept=%u full=%u",
        atomic_exchange(&pool_reused,0),atomic_exchange(&pool_kept,0),atomic_exchange(&pool_full,0));
    l_info("RIO_ARCHIVE_PRIORITY worker_pieces=%u worker_yields=%u",
        atomic_exchange(&worker_pieces,0),atomic_exchange(&worker_yields,0));
    gangstar_archive_open_report();
#ifdef __vita__
    SceKernelFreeMemorySizeInfo headroom={.size=sizeof(headroom)};
    int memory_result=sceKernelGetFreeMemorySize(&headroom);
    struct mallinfo heap=mallinfo();
    l_info("RIO_CACHE_HEADROOM actual_mib=%u user_free=%d heap_used=%u heap_arena=%u",
        (unsigned)(cache.block_count*RIO_CACHE_BLOCK_SIZE/(1024*1024)),
        memory_result<0?-1:headroom.size_user,(unsigned)heap.uordblks,(unsigned)heap.arena);
#endif

    (void)position_hits;(void)position_fallbacks;
    l_info("RIO_ARCHIVE_CURSOR deferred=%u synchronized=%u sync_errors=%u",
        atomic_exchange(&virtual_advances,0),atomic_exchange(&cursor_syncs,0),atomic_exchange(&cursor_sync_errors,0));
    l_info("RIO_ARCHIVE_READ_POSITION cached=%u queried=%u",
        atomic_exchange(&read_position_hits,0),atomic_exchange(&read_position_fallbacks,0));
    l_info("RIO_ARCHIVE_POSITION cached_queries=%u fallback_queries=%u exposed_handles=%u",
        atomic_exchange(&position_hits,0),atomic_exchange(&position_fallbacks,0),atomic_exchange(&position_exposures,0));
    RioArchiveStats s = rio_archive_cache_stats(&cache);
    (void)s;
    l_info("RIO_CACHE hit_bytes=%llu miss_bytes=%llu disk_bytes=%llu fills=%llu direct_bytes=%llu",
        (unsigned long long)s.hit_bytes, (unsigned long long)s.miss_bytes,
        (unsigned long long)s.disk_bytes, (unsigned long long)s.fills,
        (unsigned long long)s.direct_bytes);
    l_info("RIO_CACHE_PROTECT blocks=%u limit=%u hit_bytes=%llu miss_bytes=%llu", s.protected_blocks,
        cache.protect_limit, (unsigned long long)s.protected_hit_bytes, (unsigned long long)s.protected_miss_bytes);
    {
        uint64_t fills[32]; unsigned n;
        while ((n = rio_archive_cache_protect_new_fills(&cache, fills, 32))) {
            char line[32 * 11 + 1]; size_t used = 0; line[0] = 0;
            for (unsigned i = 0; i < n; ++i)
                used += (size_t)snprintf(line + used, sizeof(line) - used, i ? ",%u" : "%u", (unsigned)(fills[i] / 1024u));
            l_info("RIO_PROTECT_FILL kib=%s", line);
        }
    }
    for (unsigned i = 0; i < trace_count; ++i) {
        struct ReadTrace *t = &traces[i];
        (void)t;
        l_info("RIO_ARCHIVE frame=%u archive=%d offset=%llu requested=%llu returned=%llu elapsed_us=%llu disk_bytes=%llu disk_us=%llu disk_calls=%u first_fill=%llu last_fill=%llu",
            t->frame, t->archive, (unsigned long long)t->offset,
            (unsigned long long)t->requested, (unsigned long long)t->returned,
            (unsigned long long)t->elapsed, (unsigned long long)t->disk_bytes,
            (unsigned long long)t->disk_us, t->disk_calls,
            (unsigned long long)t->first_fill, (unsigned long long)t->last_fill);
    }
    if (trace_dropped) { l_info("RIO_ARCHIVE dropped=%u", trace_dropped); }
    trace_count = trace_dropped = 0;
}
