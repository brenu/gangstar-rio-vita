#include "gangstar_diagnostics.h"
/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2021      Rinnegatamante
 * Copyright (C) 2022-2024 Volodymyr Atamanenko
 * Copyright (C) 2026      Ellie J Turner
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

/**
 * @file  dynlib.c
 * @brief Resolving dynamic imports of the .so.
 */

#include <psp2/kernel/clib.h>
#include <stdio.h>
#include "gangstar_archive_cache.h"
#include "gangstar_loose_index.h"
#include "gangstar_asset_perf.h"
#include "gangstar_wait_perf.h"
#include "gangstar_audio_probe.h"
#include "gangstar_heap_usage.h"
#include "gangstar_memory_relief.h"
#include "gangstar_lightmap_pool.h"
#include "gangstar_spawn_gc.h"
#ifdef GANGSTAR_FAST_SMALL_MEMCPY
void *gangstar_memcpy(void *, const void *, size_t);
void gangstar_aeabi_memcpy(void *, const void *, size_t);
#define RIO_MEMCPY gangstar_memcpy
#define RIO_AEABI_MEMCPY gangstar_aeabi_memcpy
#else
#define RIO_MEMCPY sceClibMemcpy
#define RIO_AEABI_MEMCPY sceClibMemcpy
#endif
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdlib.h>
#include <ctype.h>
#include <inttypes.h>
#include <malloc.h>
#include <math.h>
#include <netdb.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <zlib.h>
#include <locale.h>
#include <poll.h>
#include <time.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdatomic.h>

#include <sys/stat.h>
#include <sys/unistd.h>
#include <sys/socket.h>
#include <sys/time.h>

extern void *_ZdaPv;
extern void *_ZdlPv;
extern void *_Znaj;
extern void *_Znwj;

#include <so_util/so_util.h>
#include <utime.h>

#include "utils/glutil.h"
#include "utils/utils.h"
#include "utils/logger.h"
#include "utils/dialog.h"
#include "gangstar_platform.h"
#include "gangstar_dynlink.h"

#ifdef USE_SCELIBC_IO
#include <libc_bridge/libc_bridge.h>
#endif

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include "reimpl/errno.h"
#include "reimpl/io.h"
#include "reimpl/log.h"
#include "reimpl/mem.h"
#include "reimpl/pthr.h"
#include "reimpl/sys.h"
#include "reimpl/egl.h"
#include "reimpl/time64.h"
#include "reimpl/asset_manager.h"
#if defined(GANGSTAR_STATIC_BUFFERS) && !defined(GANGSTAR_GL_QUEUE)   // the queue puts it in front itself
void gangstar_static_attrib_pointer(void);
#define RIO_ATTRIB_POINTER gangstar_static_attrib_pointer
#else
#define RIO_ATTRIB_POINTER glVertexAttribPointer_soloader
#endif


const unsigned int __page_size = PAGE_SIZE;

// Imports specific to the supplied Gangstar Rio build. The account/syslog
// wrappers keep Android's optional logging and identity queries from blocking
// native initialization. GLES 3D texture calls are explicit fail-fast stubs:
// VitaGL's pinned build has no 3D texture implementation, so these must never
// silently claim to render correctly.
// The engine also loads core GLES functions through EGL. Keep those calls
// on the same diagnostic wrappers without advertising unsupported extensions.
#ifdef GANGSTAR_ATLAS_STREAMING
void gangstar_atlas_stream_deleted(int count, const unsigned *names);
// A pending atlas swap must never target a deleted (and reusable) texture name.
static void gangstar_delete_textures(GLsizei count, const GLuint *names) {
    gangstar_atlas_stream_deleted((int)count, (const unsigned *)names);
    glDeleteTextures(count, names);
}
#define RIO_DELETE_TEXTURES gangstar_delete_textures
#else
#define RIO_DELETE_TEXTURES glDeleteTextures
#endif
#ifdef GANGSTAR_SKIP_FLUSH
/* The engine flushes at the end of every frame, right before the swap that
 * submits it anyway. vitaGL answers by ending the GPU scene and opening
 * another: a second full-screen pass, loaded and stored with nothing in it. */
int gangstar_keep_flush;
static void gangstar_flush(void) { if (gangstar_keep_flush) glFlush(); }
#define RIO_FLUSH gangstar_flush
#else
#define RIO_FLUSH glFlush
#endif
static void *gangstar_egl_get_proc_address(const char *name) {
    if (!name) return NULL;
    void *real = (void *)eglGetProcAddress(name);
    if (!real) return real;
    if (!strcmp(name, "glGetUniformLocation")) return (void *)glGetUniformLocation_soloader;
    if (!strcmp(name, "glUniformMatrix4fv")) return (void *)glUniformMatrix4fv_soloader;
    if (!strcmp(name, "glUniform4fv")) return (void *)glUniform4fv_soloader;
    if (!strcmp(name, "glUniform4f")) return (void *)glUniform4f_soloader;
    if (!strcmp(name, "glUniform1i")) return (void *)glUniform1i_soloader;
    if (!strcmp(name, "glDrawArrays")) return (void *)glDrawArrays_soloader;
    if (!strcmp(name, "glDrawElements")) return (void *)glDrawElements_soloader;
    if (!strcmp(name, "glShaderSource")) return (void *)glShaderSource_soloader;
    if (!strcmp(name, "glCompileShader")) return (void *)glCompileShader_soloader;
    if (!strcmp(name, "glLinkProgram")) return (void *)glLinkProgram_soloader;
    if (!strcmp(name, "glGenerateMipmap") || !strcmp(name, "glGenerateMipmapOES")) return (void *)gangstar_generate_mipmap;
    if (!strcmp(name, "glTexImage2D")) return (void *)gangstar_tex_image;
    if (!strcmp(name, "glTexSubImage2D")) return (void *)gangstar_tex_sub_image;
    if (!strcmp(name, "glCompressedTexImage2D")) return (void *)gangstar_compressed_tex_image;
    if (!strcmp(name, "glDeleteTextures")) return (void *)RIO_DELETE_TEXTURES;
    if (!strcmp(name, "glVertexAttribPointer")) return (void *)RIO_ATTRIB_POINTER;
    return real;
}

static unsigned gangstar_sleep(unsigned seconds) {
    uint64_t began = gangstar_wait_begin();
    unsigned result = sleep(seconds);
    gangstar_wait_end(RIO_WAIT_SLEEP, began, (uintptr_t)__builtin_return_address(0),
        0, (uint64_t)seconds * 1000000, result, "sleep");
    return result;
}
static int gangstar_profile_connect(int fd, const struct sockaddr *address, socklen_t length) {
    uint64_t began = gangstar_wait_begin();
    int result = connect(fd, address, length);
    gangstar_wait_end(RIO_WAIT_NET, began, (uintptr_t)__builtin_return_address(0), fd, 0, result, "connect");
    return result;
}
static int gangstar_profile_poll(struct pollfd *fds, nfds_t count, int timeout) {
    uint64_t began = gangstar_wait_begin();
    int result = poll(fds, count, timeout);
    gangstar_wait_end(RIO_WAIT_NET, began, (uintptr_t)__builtin_return_address(0), 0,
        timeout > 0 ? (uint64_t)timeout * 1000 : 0, result, "poll");
    return result;
}
static int gangstar_profile_select(int count, fd_set *readfds, fd_set *writefds,
    fd_set *errors, struct timeval *timeout) {
    uint64_t requested = timeout && timeout->tv_sec >= 0 && timeout->tv_usec >= 0
        ? (uint64_t)timeout->tv_sec * 1000000 + timeout->tv_usec : 0;
    uint64_t began = gangstar_wait_begin();
    int result = select(count, readfds, writefds, errors, timeout);
    gangstar_wait_end(RIO_WAIT_NET, began, (uintptr_t)__builtin_return_address(0), 0, requested, result, "select");
    return result;
}
static int gangstar_profile_getaddrinfo(const char *node, const char *service,
    const struct addrinfo *hints, struct addrinfo **out) {
    uint64_t began = gangstar_wait_begin();
    int result = getaddrinfo(node, service, hints, out);
    gangstar_wait_end(RIO_WAIT_NET, began, (uintptr_t)__builtin_return_address(0), 0, 0, result, "getaddrinfo");
    return result;
}
static ssize_t gangstar_profile_recv(int fd, void *buffer, size_t size, int flags) {
    uint64_t began = gangstar_wait_begin();
    ssize_t result = recv(fd, buffer, size, flags);
    gangstar_wait_end(RIO_WAIT_NET, began, (uintptr_t)__builtin_return_address(0), fd, 0, result, "recv");
    return result;
}
/* The engine's own locks wait with usleep(0), meaning "let the others run". Here
 * that returned at once: a loader waiting for a street the frame thread had
 * locked kept the frame thread's core to itself (same priority, and the frame
 * thread may not move to another core), so the lock was never released and the
 * game froze. On Android the call sleeps about 50 us. */
atomic_uint gangstar_zero_sleeps;
int gangstar_usleep(useconds_t microseconds) {
    if (!microseconds) { atomic_fetch_add_explicit(&gangstar_zero_sleeps, 1, memory_order_relaxed); microseconds = 10; }
    uint64_t began = gangstar_wait_begin();
    int result = usleep(microseconds);
    gangstar_wait_end(RIO_WAIT_SLEEP, began, (uintptr_t)__builtin_return_address(0),
        0, microseconds, result, "usleep");
    return result;
}
static int gangstar_nanosleep(const struct timespec *request, struct timespec *remaining) {
    uint64_t requested = request && request->tv_sec >= 0 && request->tv_nsec >= 0
        ? (uint64_t)request->tv_sec * 1000000 + request->tv_nsec / 1000 : 0;
    uint64_t began = gangstar_wait_begin();
    int result = nanosleep(request, remaining);
    gangstar_wait_end(RIO_WAIT_SLEEP, began, (uintptr_t)__builtin_return_address(0),
        0, requested, result, "nanosleep");
    return result;
}
/* Invalidate before mutations; existing filesystem behavior remains unchanged. */
#ifdef GANGSTAR_SAVE_WRITER
#include "gangstar_save_writer.h"
#else
#define rio_save_settle(path) ((void)0)
#define rio_save_forget(path) ((void)0)
#endif
static int gangstar_index_mkdir(const char *p,mode_t m) { rio_loose_index_mutation(p);rio_save_forget(p);return mkdir(p,m); }
static int gangstar_index_remove(const char *p) { rio_loose_index_mutation(p);rio_save_forget(p);return remove(p); }
static int gangstar_index_unlink(const char *p) { rio_loose_index_mutation(p);rio_save_forget(p);return unlink(p); }
static int gangstar_index_rmdir(const char *p) { rio_loose_index_mutation(p);rio_save_forget(p);return rmdir(p); }
static int gangstar_index_rename(const char *a,const char *b) {
    rio_loose_index_mutation(a);rio_loose_index_mutation(b);rio_save_forget(a);rio_save_forget(b);return rename(a,b);
}
static FILE *gangstar_profile_fopen(const char *path, const char *mode) {
    uint64_t began = gangstar_wait_begin();
    FILE *result = fopen_soloader(path, mode);
    gangstar_wait_end_context(RIO_WAIT_FILE, began, (uintptr_t)__builtin_return_address(0),
        (uintptr_t)result, 0, result ? 0 : -1, "fopen",path,0);
    return result;
}
static int gangstar_profile_stat(const char *path, stat64_bionic *out) {
    uint64_t began = gangstar_wait_begin();
    int result = stat_soloader(path, out);
    gangstar_wait_end_context(RIO_WAIT_FILE, began, (uintptr_t)__builtin_return_address(0),
        0, 0, result, "stat",path,0);
    return result;
}
static int gangstar_profile_fstat(int fd, stat64_bionic *out) {
    uint64_t began = gangstar_wait_begin();
    int result = fstat_soloader(fd, out);
    gangstar_wait_end(RIO_WAIT_FILE, began, (uintptr_t)__builtin_return_address(0),
        (uintptr_t)fd, 0, result, "fstat");
    return result;
}
static int gangstar_profile_access(const char *path, int mode) {
    uint64_t began = gangstar_wait_begin();
    rio_save_settle(path);
    int result = access(path, mode);
    gangstar_wait_end(RIO_WAIT_FILE, began, (uintptr_t)__builtin_return_address(0),
        0, 0, result, "access");
    return result;
}
static uint64_t audio_io_begin(void) { return rio_audio_scope_active()?rio_diagnostic_clock():0; }
static void audio_io_end(unsigned kind,uint64_t began) {
    if(began) { int saved=errno;rio_audio_phase(kind,rio_diagnostic_clock()-began);errno=saved; }
}
static int gangstar_audio_fseeko(FILE *stream,off_t offset,int origin) {
    uint64_t began=audio_io_begin();int result=fseeko(stream,offset,origin);
    audio_io_end(RIO_AUDIO_SEEK,began);return result;
}
static long gangstar_audio_ftell(FILE *stream) {
    uint64_t began=audio_io_begin();long result=ftell(stream);
    audio_io_end(RIO_AUDIO_TELL,began);return result;
}
static off_t gangstar_audio_ftello(FILE *stream) {
    uint64_t began=audio_io_begin();off_t result=ftello(stream);
    audio_io_end(RIO_AUDIO_TELL,began);return result;
}
static off_t gangstar_audio_lseek(int fd,off_t offset,int origin) {
    uint64_t began=audio_io_begin();off_t result=gangstar_archive_seek(fd,offset,origin);
    audio_io_end(RIO_AUDIO_SEEK,began);return result;
}
static int gangstar_profile_fseek(FILE *stream, long offset, int origin) {
    uint64_t audio_began=audio_io_begin();
    uint64_t began = gangstar_wait_begin();
    int result = fseek(stream, offset, origin);
    audio_io_end(RIO_AUDIO_SEEK,audio_began);
    gangstar_wait_end(RIO_WAIT_FILE, began, (uintptr_t)__builtin_return_address(0),
        (uintptr_t)stream, 0, result, "fseek");
    return result;
}
static uid_t gangstar_get_uid(void) { return 0; }
static uid_t gangstar_get_euid(void) { return 0; }
static gid_t gangstar_get_gid(void) { return 0; }
static gid_t gangstar_get_egid(void) { return 0; }

static struct passwd *gangstar_getpwuid(uid_t uid) {
    static struct passwd user;
    static char name[] = "vita";
    static char password[] = "";
    static char home[] = DATA_PATH;
    static char shell[] = "/bin/sh";
    (void)uid;
    memset(&user, 0, sizeof(user));
    user.pw_name = name;
    user.pw_passwd = password;
    user.pw_uid = 0;
    user.pw_gid = 0;
    user.pw_dir = home;
    user.pw_shell = shell;
    return &user;
}

static void gangstar_openlog(const char *ident, int option, int facility) {
    (void)ident; (void)option; (void)facility;
}

static void gangstar_closelog(void) {}

static void gangstar_syslog(int priority, const char *format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    l_info("Android syslog[%d]: %s", priority, message);
}

#ifdef __vita__
/* See gangstar_heap_usage.h: mallinfo() holds the malloc lock for a walk of
 * every free chunk, so guards read a recent value instead of walking per call. */
static _Atomic uint32_t heap_recent_used, heap_recent_left;
static _Atomic uint64_t heap_recent_at;
#ifndef GANGSTAR_RELEASE_BUILD
static atomic_uint heap_walks, heap_recent_reads;
static _Atomic uint64_t heap_walk_us, heap_walk_max_us, heap_walk_active, heap_walk_last_end;
#endif
size_t gangstar_heap_used_exact(void) {
#ifndef GANGSTAR_RELEASE_BUILD
    uint64_t began = sceKernelGetProcessTimeWide();
    atomic_store(&heap_walk_active, began);
#endif
    struct mallinfo heap = mallinfo();
    uint64_t now = sceKernelGetProcessTimeWide();
#ifndef GANGSTAR_RELEASE_BUILD
    atomic_store(&heap_walk_active, 0);
    atomic_store(&heap_walk_last_end, now);
    uint64_t spent = now - began, max = atomic_load(&heap_walk_max_us);
    atomic_fetch_add(&heap_walks, 1);
    atomic_fetch_add(&heap_walk_us, spent);
    while (spent > max && !atomic_compare_exchange_weak(&heap_walk_max_us, &max, spent)) {}
#endif
    atomic_store(&heap_recent_used, (uint32_t)heap.uordblks);
    atomic_store(&heap_recent_left, RIO_HEAP_RECENT_CALLS);
    atomic_store(&heap_recent_at, now);
    return (size_t)heap.uordblks;
}
size_t gangstar_heap_used_recent(void) {
    uint64_t now = sceKernelGetProcessTimeWide(), at = atomic_load(&heap_recent_at);
    unsigned left = atomic_load(&heap_recent_left);
    // Races only cost an extra walk or one extra cached read.
    if (!at || now - at >= RIO_HEAP_RECENT_US || !left) return gangstar_heap_used_exact();
    atomic_fetch_sub(&heap_recent_left, 1);
#ifndef GANGSTAR_RELEASE_BUILD
    atomic_fetch_add(&heap_recent_reads, 1);
#endif
    return atomic_load(&heap_recent_used);
}
#endif
#ifndef GANGSTAR_RELEASE_BUILD
// Audio-thread allocations: the emitter lock is held across VoxAlloc/VoxFree.
static uint64_t audio_alloc_begin(void) { return rio_audio_scope_active() ? rio_diagnostic_clock() : 0; }
static void audio_alloc_end(uint64_t began) {
    if (!began) return;
    int saved = errno;
    uint64_t spent = rio_diagnostic_clock() - began;
#ifdef __vita__
    int overlapped = spent >= 1000 &&
        (atomic_load(&heap_walk_active) || atomic_load(&heap_walk_last_end) >= began);
#else
    int overlapped = 0;
#endif
    rio_audio_alloc(spent, overlapped);
    errno = saved;
}
#else
static inline uint64_t audio_alloc_begin(void) { return 0; }
static inline void audio_alloc_end(uint64_t began) { (void)began; }
#endif

/* Allocation-free ledger: all large buffers; optional sparse small-allocation
 * sampling for short diagnostic runs. Normal builds exclude small objects. */
#define RIO_HEAP_TRACK_MIN (4u * 1024u)
#define RIO_HEAP_TRACK_SLOTS 16384u
#define RIO_HEAP_TRACK_TOMBSTONE ((void *)(uintptr_t)1)
typedef struct { void *ptr; uint32_t size; uintptr_t caller; } RioHeapTrack;
static RioHeapTrack rio_heap_tracks[RIO_HEAP_TRACK_SLOTS];
static atomic_flag rio_heap_track_lock = ATOMIC_FLAG_INIT;
static uint64_t rio_heap_track_bytes, rio_heap_track_peak;
static uint32_t rio_heap_track_count, rio_heap_track_dropped;

static void rio_heap_lock(void) {
    while (atomic_flag_test_and_set_explicit(&rio_heap_track_lock, memory_order_acquire)) {}
}
static void rio_heap_unlock(void) {
    atomic_flag_clear_explicit(&rio_heap_track_lock, memory_order_release);
}
#ifdef GANGSTAR_HEAP_TRACE
// Mix all pointer bits: selecting low address bits biases aligned allocations.
static int rio_heap_sample(const void *ptr) {
    uint32_t x=(uint32_t)(uintptr_t)ptr;
    x^=x>>16;x*=UINT32_C(0x7feb352d);x^=x>>15;
    x*=UINT32_C(0x846ca68b);x^=x>>16;
    return (x>>22)==0; // 1/1024, independent of pointer alignment.
}
#define RIO_HEAP_SMALL_RATE 1024u
#else
#define RIO_HEAP_SMALL_RATE 0u
#endif
#define RIO_HEAP_REPORT_SITES 24u
static unsigned rio_heap_hash(const void *ptr) {
    return (unsigned)(((uintptr_t)ptr >> 4) * UINT32_C(2654435761)) & (RIO_HEAP_TRACK_SLOTS - 1);
}
static unsigned rio_heap_find(const void *ptr) {
    unsigned slot = rio_heap_hash(ptr);
    for (unsigned n = 0; n < RIO_HEAP_TRACK_SLOTS; ++n) {
        unsigned i = (slot + n) & (RIO_HEAP_TRACK_SLOTS - 1);
        if (!rio_heap_tracks[i].ptr) return RIO_HEAP_TRACK_SLOTS;
        if (rio_heap_tracks[i].ptr == ptr) return i;
    }
    return RIO_HEAP_TRACK_SLOTS;
}
static void rio_heap_remove(unsigned i) {
    if (i >= RIO_HEAP_TRACK_SLOTS || !rio_heap_tracks[i].ptr) return;
    rio_heap_track_bytes -= rio_heap_tracks[i].size;
    --rio_heap_track_count;
    // Backshift the probe cluster rather than accumulating tombstones. A long
    // session must not make every untracked free scan the entire table.
    unsigned hole=i, next=(i+1)&(RIO_HEAP_TRACK_SLOTS-1);
    unsigned scanned=0;
    while (rio_heap_tracks[next].ptr && scanned++ < RIO_HEAP_TRACK_SLOTS-1) {
        unsigned home=rio_heap_hash(rio_heap_tracks[next].ptr);
        if (((next-home)&(RIO_HEAP_TRACK_SLOTS-1)) >=
            ((hole-home)&(RIO_HEAP_TRACK_SLOTS-1))) {
            rio_heap_tracks[hole]=rio_heap_tracks[next]; hole=next;
        }
        next=(next+1)&(RIO_HEAP_TRACK_SLOTS-1);
    }
    rio_heap_tracks[hole]=(RioHeapTrack){0};
}
static int rio_heap_insert(void *ptr, size_t size, uintptr_t caller) {
    if (!ptr || !size) return 1;
    if (size < RIO_HEAP_TRACK_MIN) {
#ifdef GANGSTAR_HEAP_TRACE
        if(!rio_heap_sample(ptr))return 1;
        size*=RIO_HEAP_SMALL_RATE;
#else
        return 1;
#endif
    }
    unsigned slot = rio_heap_hash(ptr), tombstone = RIO_HEAP_TRACK_SLOTS;
    for (unsigned n = 0; n < RIO_HEAP_TRACK_SLOTS; ++n) {
        unsigned i = (slot + n) & (RIO_HEAP_TRACK_SLOTS - 1);
        if (rio_heap_tracks[i].ptr == ptr) { rio_heap_tracks[i].caller=caller; return 1; }
        if (rio_heap_tracks[i].ptr == RIO_HEAP_TRACK_TOMBSTONE && tombstone == RIO_HEAP_TRACK_SLOTS)
            tombstone = i;
        if (!rio_heap_tracks[i].ptr) {
            if (tombstone != RIO_HEAP_TRACK_SLOTS) i = tombstone;
            rio_heap_tracks[i] = (RioHeapTrack){ptr, (uint32_t)size, caller};
            rio_heap_track_bytes += size;
            ++rio_heap_track_count;
            if (rio_heap_track_bytes > rio_heap_track_peak) rio_heap_track_peak = rio_heap_track_bytes;
            return 1;
        }
    }
    if (tombstone != RIO_HEAP_TRACK_SLOTS) {
        rio_heap_tracks[tombstone] = (RioHeapTrack){ptr, (uint32_t)size, caller};
        rio_heap_track_bytes += size;
        ++rio_heap_track_count;
        if (rio_heap_track_bytes > rio_heap_track_peak) rio_heap_track_peak = rio_heap_track_bytes;
        return 1;
    }
    ++rio_heap_track_dropped;
    return 0;
}
static void rio_heap_allocated(void *ptr, size_t size, uintptr_t caller) {
#if defined(GANGSTAR_RELEASE_BUILD) && !defined(GANGSTAR_HEAP_TRACE)
    // Only diagnostic reports read this ledger; release frees must not take
    // a global spinlock and probe a 16K-entry table on every call.
    (void)ptr;(void)size;(void)caller; return;
#endif
    if (size < RIO_HEAP_TRACK_MIN) {
#ifdef GANGSTAR_HEAP_TRACE
        if(!rio_heap_sample(ptr))return;
#else
        return;
#endif
    }
    rio_heap_lock(); rio_heap_insert(ptr, size, caller); rio_heap_unlock();
}
static void rio_heap_freed(void *ptr) {
#if defined(GANGSTAR_RELEASE_BUILD) && !defined(GANGSTAR_HEAP_TRACE)
    // Only diagnostic reports read this ledger; release frees must not take
    // a global spinlock and probe a 16K-entry table on every call.
    (void)ptr; return;
#endif
    if (!ptr) return;
#ifdef GANGSTAR_HEAP_TRACE
    if(!rio_heap_sample(ptr) && malloc_usable_size(ptr)<RIO_HEAP_TRACK_MIN)return;
#endif
    rio_heap_lock(); rio_heap_remove(rio_heap_find(ptr)); rio_heap_unlock();
}
static void rio_heap_reallocated(void *old_ptr, void *new_ptr, size_t size, uintptr_t caller) {
#if defined(GANGSTAR_RELEASE_BUILD) && !defined(GANGSTAR_HEAP_TRACE)
    // Only diagnostic reports read this ledger; release frees must not take
    // a global spinlock and probe a 16K-entry table on every call.
    (void)old_ptr;(void)new_ptr;(void)size;(void)caller; return;
#endif
    rio_heap_lock();
    unsigned i = old_ptr ? rio_heap_find(old_ptr) : RIO_HEAP_TRACK_SLOTS;
    int tracked = i < RIO_HEAP_TRACK_SLOTS;
    uintptr_t origin = tracked ? rio_heap_tracks[i].caller : caller;
    if (tracked) rio_heap_remove(i);
    if (new_ptr) rio_heap_insert(new_ptr, size, origin);
    rio_heap_unlock();
}

void gangstar_host_heap_allocated(void *ptr,size_t size,uintptr_t caller) {
    rio_heap_allocated(ptr,size,caller);
}
void gangstar_host_heap_freed(void *ptr) { rio_heap_freed(ptr); }
void gangstar_host_heap_reallocated(void *old_ptr,void *new_ptr,size_t size,uintptr_t caller) {
    rio_heap_reallocated(old_ptr,new_ptr,size,caller);
}

void gangstar_heap_diag_report(unsigned frame) {
    struct { uintptr_t caller; uint32_t count; uint64_t bytes; } top[RIO_HEAP_REPORT_SITES] = {{0}};
    struct { uintptr_t caller; uint32_t count; uint64_t bytes; } sites[512] = {{0}};
    uint32_t count, dropped;
    uint64_t bytes, peak;
    unsigned site_count = 0;
    rio_heap_lock();
    count = rio_heap_track_count; dropped = rio_heap_track_dropped;
    bytes = rio_heap_track_bytes; peak = rio_heap_track_peak;
    for (unsigned i = 0; i < RIO_HEAP_TRACK_SLOTS; ++i) {
        RioHeapTrack *entry = &rio_heap_tracks[i];
        if (!entry->ptr || entry->ptr == RIO_HEAP_TRACK_TOMBSTONE) continue;
        unsigned j;
        for (j = 0; j < site_count; ++j) if (sites[j].caller == entry->caller) break;
        if (j == site_count) {
            if (site_count == sizeof(sites) / sizeof(sites[0])) continue;
            sites[site_count++] = (typeof(sites[0])){entry->caller, 0, 0};
        }
        ++sites[j].count; sites[j].bytes += entry->size;
    }
    rio_heap_unlock();
    for (unsigned i = 0; i < site_count; ++i) {
        unsigned smallest = 0;
        for (unsigned j = 1; j < RIO_HEAP_REPORT_SITES; ++j) if (top[j].bytes < top[smallest].bytes) smallest = j;
        if (sites[i].bytes > top[smallest].bytes) {
            top[smallest].caller = sites[i].caller;
            top[smallest].count = sites[i].count;
            top[smallest].bytes = sites[i].bytes;
        }
    }
    l_info("RIO_HEAP_LIVE frame=%u exact_min_bytes=%u small_sample_rate=%u tracked_allocs=%u estimated_mib=%llu estimated_peak_mib=%llu table_dropped=%u",
        frame, RIO_HEAP_TRACK_MIN, RIO_HEAP_SMALL_RATE, count, (unsigned long long)(bytes / (1024 * 1024)),
        (unsigned long long)(peak / (1024 * 1024)), dropped);
    for (unsigned i = 0; i < RIO_HEAP_REPORT_SITES; ++i) if (top[i].count)
        l_info("RIO_HEAP_SITE frame=%u caller=%p sampled_allocs=%u estimated_bytes=%llu",
            frame, (void *)top[i].caller, top[i].count, (unsigned long long)top[i].bytes);
#if defined(__vita__) && !defined(GANGSTAR_RELEASE_BUILD)
    l_info("RIO_HEAP_WALK frame=%u walks=%u walk_us=%llu walk_max_us=%llu recent_reads=%u",
        frame, atomic_exchange(&heap_walks, 0), (unsigned long long)atomic_exchange(&heap_walk_us, 0),
        (unsigned long long)atomic_exchange(&heap_walk_max_us, 0), atomic_exchange(&heap_recent_reads, 0));
#endif
}

static void gangstar_allocation_failed(const char *operation, size_t size, uintptr_t caller) {
    static atomic_uint failures;
    if (atomic_fetch_add(&failures, 1) >= 16) return;
    struct mallinfo memory = mallinfo();
    l_error("Gangstar %s failed: size=%u caller=%p thread=%d heap_used=%u heap_free=%u arena=%u",
        operation, (unsigned)size, (void *)caller, sceKernelGetThreadId(), (unsigned)memory.uordblks,
        (unsigned)memory.fordblks, (unsigned)memory.arena);
}
static void *gangstar_malloc(size_t size) {
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    uint64_t audio = audio_alloc_begin();
    void *result = gangstar_lightmap_pool_get(size);
    if (!result) result = malloc(size);
    while (!result && size && gangstar_memory_relieve(size)) result = malloc(size);
    audio_alloc_end(audio);
    if (!result && size) gangstar_allocation_failed("malloc", size, caller);
    if (result) rio_heap_allocated(result, size, caller);
    return result;
}
static void *gangstar_calloc(size_t count, size_t size) {
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    uint64_t audio = audio_alloc_begin();
    void *result = calloc(count, size);
    while (!result && count && size && count <= SIZE_MAX / size && gangstar_memory_relieve(count * size))
        result = calloc(count, size);
    audio_alloc_end(audio);
    if (!result && count && size)
        gangstar_allocation_failed("calloc", count <= SIZE_MAX / size ? count * size : SIZE_MAX, caller);
    if (result && size && count <= SIZE_MAX / size) rio_heap_allocated(result, count * size, caller);
    return result;
}
static void *gangstar_realloc(void *ptr, size_t size) {
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    uint64_t audio = audio_alloc_begin();
    if (gangstar_lightmap_pool_owns(ptr)) {
        // Only whole-chain buffers live in the pool; any resize leaves it.
        void *moved = size ? malloc(size) : NULL;
        if (moved) memcpy(moved, ptr, size < RIO_LIGHTMAP_SLOT_BYTES ? size : RIO_LIGHTMAP_SLOT_BYTES);
        if (moved || !size) { rio_heap_freed(ptr); gangstar_lightmap_pool_put(ptr); }
        if (moved) rio_heap_allocated(moved, size, caller);
        audio_alloc_end(audio);
        return moved;
    }
    void *result = realloc(ptr, size);
    while (!result && size && gangstar_memory_relieve(size)) result = realloc(ptr, size);
    audio_alloc_end(audio);
    if (!result && size) gangstar_allocation_failed("realloc", size, caller);
    if (result || !size) rio_heap_reallocated(ptr, result, size, caller);
    return result;
}
static void gangstar_free(void *ptr) {
    gangstar_spawn_gc_forget(ptr);
    rio_heap_freed(ptr);
    if (gangstar_lightmap_pool_put(ptr)) return;
    uint64_t audio = audio_alloc_begin();
    free(ptr);
    audio_alloc_end(audio);
}
// operator new retries after each call; without a handler it throws.
extern void *_ZSt15set_new_handlerPFvvE(void (*)(void));
static void gangstar_new_relief(void) {
    if (!gangstar_memory_relieve(0)) _ZSt15set_new_handlerPFvvE(NULL);
}
void gangstar_install_new_relief(void) { _ZSt15set_new_handlerPFvvE(gangstar_new_relief); }
static void *gangstar_new(size_t size) {
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    uint64_t audio = audio_alloc_begin();
    void *result = gangstar_lightmap_pool_get(size);
    if (!result) result = ((void *(*)(size_t))_Znwj)(size);
    audio_alloc_end(audio);
    if (result) rio_heap_allocated(result, size, caller);
    return result;
}
static void *gangstar_new_array(size_t size) {
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    uint64_t audio = audio_alloc_begin();
    void *result = gangstar_lightmap_pool_get(size);
    if (!result) result = ((void *(*)(size_t))_Znaj)(size);
    audio_alloc_end(audio);
    if (result) rio_heap_allocated(result, size, caller);
    return result;
}
static void gangstar_delete(void *ptr) {
    gangstar_spawn_gc_forget(ptr);
    rio_heap_freed(ptr);
    if (gangstar_lightmap_pool_put(ptr)) return;
    uint64_t audio = audio_alloc_begin();
    ((void (*)(void *))_ZdlPv)(ptr);
    audio_alloc_end(audio);
}
static void gangstar_delete_array(void *ptr) {
    rio_heap_freed(ptr);
    if (gangstar_lightmap_pool_put(ptr)) return;
    uint64_t audio = audio_alloc_begin();
    ((void (*)(void *))_ZdaPv)(ptr);
    audio_alloc_end(audio);
}

static void *gangstar_new_array_nothrow(size_t size, const void *tag) {
    (void)tag;
    return gangstar_malloc(size);
}

static void gangstar_unsupported_3d(const char *symbol) {
    fatal_error("Gangstar requires unsupported GLES 3D texture entry point: %s", symbol);
}

static void gangstar_gl_tex_image_3d(GLenum target, GLint level, GLenum internal,
        GLsizei width, GLsizei height, GLsizei depth, GLint border,
        GLenum format, GLenum type, const GLvoid *pixels) {
    (void)target; (void)level; (void)internal; (void)width; (void)height;
    (void)depth; (void)border; (void)format; (void)type; (void)pixels;
    gangstar_unsupported_3d("glTexImage3DOES");
}

static void gangstar_gl_tex_sub_image_3d(GLenum target, GLint level,
        GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth,
        GLenum format, GLenum type, const GLvoid *pixels) {
    (void)target; (void)level; (void)x; (void)y; (void)z;
    (void)width; (void)height; (void)depth; (void)format; (void)type; (void)pixels;
    gangstar_unsupported_3d("glTexSubImage3DOES");
}

static void gangstar_gl_compressed_tex_image_3d(GLenum target, GLint level,
        GLenum format, GLsizei width, GLsizei height, GLsizei depth,
        GLint border, GLsizei size, const GLvoid *data) {
    (void)target; (void)level; (void)format; (void)width; (void)height;
    (void)depth; (void)border; (void)size; (void)data;
    gangstar_unsupported_3d("glCompressedTexImage3DOES");
}

static void gangstar_gl_compressed_tex_sub_image_3d(GLenum target, GLint level,
        GLint x, GLint y, GLint z, GLsizei width, GLsizei height, GLsizei depth,
        GLenum format, GLsizei size, const GLvoid *data) {
    (void)target; (void)level; (void)x; (void)y; (void)z;
    (void)width; (void)height; (void)depth; (void)format; (void)size; (void)data;
    gangstar_unsupported_3d("glCompressedTexSubImage3DOES");
}

extern void * _ZNSt9exceptionD2Ev;
extern void * _ZSt17__throw_bad_allocv;
extern void * _ZSt9terminatev;
extern void * _ZdaPv;
extern void * _ZdlPv;
extern void * _Znaj;
extern void * __cxa_allocate_exception;
extern void * __cxa_begin_catch;
extern void * __cxa_end_catch;
extern void * __cxa_free_exception;
extern void * __cxa_rethrow;
extern void * __cxa_throw;
extern void * __gxx_personality_v0;
extern void *_ZNSt8bad_castD1Ev;
extern void *_ZTISt8bad_cast;
extern void *_ZTISt9exception;
extern void *_ZTVN10__cxxabiv117__class_type_infoE;
extern void *_ZTVN10__cxxabiv120__si_class_type_infoE;
extern void *_ZTVN10__cxxabiv121__vmi_class_type_infoE;
extern void *_Znwj;
extern void *__aeabi_atexit;
extern void *__aeabi_d2lz;
extern void *__aeabi_d2ulz;
extern void *__aeabi_dadd;
extern void *__aeabi_dcmpgt;
extern void *__aeabi_dcmplt;
extern void *__aeabi_ddiv;
extern void *__aeabi_dmul;
extern void *__aeabi_f2lz;
extern void *__aeabi_f2ulz;
extern void *__aeabi_i2d;
extern void *__aeabi_idiv;
extern void *__aeabi_idivmod;
extern void *__aeabi_l2d;
extern void *__aeabi_l2f;
extern void *__aeabi_ldivmod;
extern void *__aeabi_memclr;
extern void *__aeabi_memcpy;
extern void *__aeabi_memmove;
extern void *__aeabi_memset4;
extern void *__aeabi_memset8;
extern void *__aeabi_memset;
extern void *__aeabi_ui2d;
extern void *__aeabi_uidiv;
extern void *__aeabi_uidivmod;
extern void *__aeabi_ul2d;
extern void *__aeabi_ul2f;
extern void *__aeabi_uldivmod;
extern void *__aeabi_unwind_cpp_pr0;
extern void *__aeabi_unwind_cpp_pr1;
extern void *__cxa_atexit;
extern void *__cxa_call_unexpected;
extern void *__cxa_finalize;
extern void *__cxa_guard_acquire;
extern void *__cxa_guard_release;
extern void *__cxa_pure_virtual;
extern void *__gnu_ldivmod_helper;
extern void *__gnu_unwind_frame;
extern void *__srget;
extern void *__stack_chk_guard;
extern void *__swbuf;

extern const char *BIONIC_ctype_;
extern const short *BIONIC_tolower_tab_;
extern const short *BIONIC_toupper_tab_;

static FILE __sF_fake[3];

void *dlsym_soloader(void * handle, const char * symbol);
#ifdef GANGSTAR_REPEAT_CENSUS
void gangstar_assert2_log(const char *, int, const char *, const char *);
#endif

so_default_dynlib default_dynlib[] = {
        { "statfs", (uintptr_t)&gangstar_statfs },
        { "uname", (uintptr_t)&gangstar_uname },
        { "nice", (uintptr_t)&gangstar_nice },
        // Common C/C++ internals
        { "_ZNSt8bad_castD1Ev", (uintptr_t)&_ZNSt8bad_castD1Ev },
        { "_ZNSt9exceptionD2Ev", (uintptr_t)&_ZNSt9exceptionD2Ev },
        { "_ZSt17__throw_bad_allocv", (uintptr_t)&_ZSt17__throw_bad_allocv },
        { "_ZSt9terminatev", (uintptr_t)&_ZSt9terminatev },
        { "_ZTISt8bad_cast", (uintptr_t)&_ZTISt8bad_cast },
        { "_ZTISt9exception", (uintptr_t)&_ZTISt9exception },
        { "_ZTVN10__cxxabiv117__class_type_infoE", (uintptr_t)&_ZTVN10__cxxabiv117__class_type_infoE },
        { "_ZTVN10__cxxabiv120__si_class_type_infoE", (uintptr_t)&_ZTVN10__cxxabiv120__si_class_type_infoE },
        { "_ZTVN10__cxxabiv121__vmi_class_type_infoE", (uintptr_t)&_ZTVN10__cxxabiv121__vmi_class_type_infoE },
        { "_ZdaPv", (uintptr_t)&gangstar_delete_array },
        { "_ZdlPv", (uintptr_t)&gangstar_delete },
        { "_Znaj", (uintptr_t)&gangstar_new_array },
        { "_ZnajRKSt9nothrow_t", (uintptr_t)&gangstar_new_array_nothrow },
        { "_Znwj", (uintptr_t)&gangstar_new },
        { "__aeabi_atexit", (uintptr_t)&__aeabi_atexit },
        { "__aeabi_d2lz", (uintptr_t)&__aeabi_d2lz },
        { "__aeabi_d2ulz", (uintptr_t)&__aeabi_d2ulz },
        { "__aeabi_dadd", (uintptr_t)&__aeabi_dadd },
        { "__aeabi_dcmpgt", (uintptr_t)&__aeabi_dcmpgt },
        { "__aeabi_dcmplt", (uintptr_t)&__aeabi_dcmplt },
        { "__aeabi_ddiv", (uintptr_t)&__aeabi_ddiv },
        { "__aeabi_dmul", (uintptr_t)&__aeabi_dmul },
        { "__aeabi_f2lz", (uintptr_t)&__aeabi_f2lz },
        { "__aeabi_f2ulz", (uintptr_t)&__aeabi_f2ulz },
        { "__aeabi_i2d", (uintptr_t)&__aeabi_i2d },
        { "__aeabi_idiv", (uintptr_t)&__aeabi_idiv },
        { "__aeabi_idivmod", (uintptr_t)&__aeabi_idivmod },
        { "__aeabi_l2d", (uintptr_t)&__aeabi_l2d },
        { "__aeabi_l2f", (uintptr_t)&__aeabi_l2f },
        { "__aeabi_ldivmod", (uintptr_t)&__aeabi_ldivmod },
        { "__aeabi_memclr", (uintptr_t)&__aeabi_memclr },
        { "__aeabi_memclr4", (uintptr_t)&__aeabi_memclr },
        { "__aeabi_memclr8", (uintptr_t)&__aeabi_memclr },
        { "__aeabi_memcpy", (uintptr_t)&RIO_AEABI_MEMCPY },
        { "__aeabi_memcpy4", (uintptr_t)&RIO_AEABI_MEMCPY },
        { "__aeabi_memcpy8", (uintptr_t)&RIO_AEABI_MEMCPY },
        { "__aeabi_memmove", (uintptr_t)&__aeabi_memmove },
        { "__aeabi_memmove4", (uintptr_t)&__aeabi_memmove },
        { "__aeabi_memmove8", (uintptr_t)&__aeabi_memmove },
        { "__aeabi_memset", (uintptr_t)&__aeabi_memset },
        { "__aeabi_memset4",  (uintptr_t)&__aeabi_memset4 },
        { "__aeabi_memset8", (uintptr_t)&__aeabi_memset8 },
        { "__aeabi_ui2d", (uintptr_t)&__aeabi_ui2d },
        { "__aeabi_uidiv", (uintptr_t)&__aeabi_uidiv },
        { "__aeabi_uidivmod", (uintptr_t)&__aeabi_uidivmod },
        { "__aeabi_ul2d", (uintptr_t)&__aeabi_ul2d },
        { "__aeabi_ul2f", (uintptr_t)&__aeabi_ul2f },
        { "__aeabi_uldivmod", (uintptr_t)&__aeabi_uldivmod },
        { "__aeabi_unwind_cpp_pr0", (uintptr_t)&__aeabi_unwind_cpp_pr0 },
        { "__aeabi_unwind_cpp_pr1", (uintptr_t)&__aeabi_unwind_cpp_pr1 },
        { "__atomic_cmpxchg", (uintptr_t)&__atomic_cmpxchg },
        { "__atomic_dec", (uintptr_t)&__atomic_dec },
        { "__atomic_inc", (uintptr_t)&__atomic_inc },
        { "__atomic_swap", (uintptr_t)&__atomic_swap },
        { "__cxa_allocate_exception", (uintptr_t)&__cxa_allocate_exception },
        { "__cxa_atexit", (uintptr_t)&__cxa_atexit },
        { "__cxa_begin_catch", (uintptr_t)&__cxa_begin_catch },
        { "__cxa_begin_cleanup", (uintptr_t)&ret0 },
        { "__cxa_call_unexpected", (uintptr_t)&__cxa_call_unexpected },
        { "__cxa_end_catch", (uintptr_t)&__cxa_end_catch },
        { "__cxa_finalize", (uintptr_t)&__cxa_finalize },
        { "__cxa_free_exception", (uintptr_t)&__cxa_free_exception },
        { "__cxa_guard_acquire", (uintptr_t)&__cxa_guard_acquire },
        { "__cxa_guard_release", (uintptr_t)&__cxa_guard_release },
        { "__cxa_pure_virtual", (uintptr_t)&__cxa_pure_virtual },
        { "__cxa_rethrow", (uintptr_t)&__cxa_rethrow },
        { "__cxa_throw", (uintptr_t)&__cxa_throw },
        { "__cxa_type_match", (uintptr_t)&ret0 },
        { "__gnu_Unwind_Find_exidx", (uintptr_t)&ret0 },
        { "__gnu_ldivmod_helper", (uintptr_t)&__gnu_ldivmod_helper },
        { "__gnu_unwind_frame", (uintptr_t)&__gnu_unwind_frame },
        { "__google_potentially_blocking_region_begin", (uintptr_t)&ret0 },
        { "__google_potentially_blocking_region_end", (uintptr_t)&ret0 },
        { "__gxx_personality_v0", (uintptr_t)&__gxx_personality_v0 },
        { "__isinf", (uintptr_t)&ret0 },
        { "__page_size", (uintptr_t)&__page_size },
        { "__sF", (uintptr_t)&__sF_fake },
        { "__srget", (uintptr_t)&__srget },
        { "__stack_chk_fail", (uintptr_t)&__stack_chk_fail_soloader },
        { "__stack_chk_guard", (uintptr_t)&__stack_chk_guard },
        { "__swbuf", (uintptr_t)&__swbuf },
        { "__system_property_get", (uintptr_t)&__system_property_get_soloader },
#ifdef GANGSTAR_REPEAT_CENSUS
        { "__assert2", (uintptr_t)&gangstar_assert2_log }, // diagnostic: log failing engine assertions
#else
        { "__assert2", (uintptr_t)&ret0 }, // TODO: stub/impl
#endif
        { "dl_unwind_find_exidx", (uintptr_t)&ret0 }, // TODO: stub/impl


        // ctype
        { "_ctype_", (uintptr_t)&BIONIC_ctype_ },
        { "_tolower_tab_", (uintptr_t)&BIONIC_tolower_tab_ },
        { "_toupper_tab_", (uintptr_t)&BIONIC_toupper_tab_ },
        { "isalnum", (uintptr_t)&isalnum },
        { "isalpha", (uintptr_t)&isalpha },
        { "isblank", (uintptr_t)&isblank },
        { "iscntrl", (uintptr_t)&iscntrl },
        { "isgraph", (uintptr_t)&isgraph },
        { "islower", (uintptr_t)&islower },
        { "isprint", (uintptr_t)&isprint },
        { "ispunct", (uintptr_t)&ispunct },
        { "isspace", (uintptr_t)&isspace },
        { "isupper", (uintptr_t)&isupper },
        { "isxdigit", (uintptr_t)&isxdigit },
        { "tolower", (uintptr_t)&tolower },
        { "toupper", (uintptr_t)&toupper },


        // Android SDK standard logging
        { "__android_log_assert", (uintptr_t)&__android_log_assert },
        { "__android_log_print", (uintptr_t)&__android_log_print },
        { "__android_log_vprint", (uintptr_t)&__android_log_vprint },
        { "__android_log_write", (uintptr_t)&__android_log_write },


        // AAssetManager
        { "AAsset_close", (uintptr_t)&AAsset_close },
        { "AAsset_getLength", (uintptr_t)&AAsset_getLength },
        { "AAsset_getRemainingLength", (uintptr_t)&AAsset_getRemainingLength },
        { "AAsset_read", (uintptr_t)&AAsset_read },
        { "AAsset_seek", (uintptr_t)&AAsset_seek },
        { "AAsset_openFileDescriptor", (uintptr_t)&AAsset_openFileDescriptor },
        { "AAssetDir_close", (uintptr_t)&AAssetDir_close },
        { "AAssetDir_getNextFileName", (uintptr_t)&AAssetDir_getNextFileName },
        { "AAssetManager_fromJava", (uintptr_t)&ret1 },
        { "AAssetManager_open", (uintptr_t)&AAssetManager_open },
        { "AAssetManager_openDir", (uintptr_t)&AAssetManager_openDir },

        


        // Math
        { "acos", (uintptr_t)&acos },
        { "acosf", (uintptr_t)&acosf },
        { "arc4random", (uintptr_t)&arc4random },
        { "asin", (uintptr_t)&asin },
        { "asinf", (uintptr_t)&asinf },
        { "atan", (uintptr_t)&atan },
        { "atan2", (uintptr_t)&atan2 },
        { "atan2f", (uintptr_t)&atan2f },
        { "atanf", (uintptr_t)&atanf },
        { "ceil", (uintptr_t)&ceil },
        { "ceilf", (uintptr_t)&ceilf },
        { "cos", (uintptr_t)&cos },
        { "cosf", (uintptr_t)&cosf },
        { "cosh", (uintptr_t)&cosh },
        { "exp", (uintptr_t)&exp },
        { "exp2", (uintptr_t)&exp2 },
        { "exp2f", (uintptr_t)&exp2f },
        { "expf", (uintptr_t)&expf },
        { "floor", (uintptr_t)&floor },
        { "floorf", (uintptr_t)&floorf },
        { "fmax", (uintptr_t)&fmax },
        { "fmaxf", (uintptr_t)&fmaxf },
        { "fmin", (uintptr_t)&fmin },
        { "fminf", (uintptr_t)&fminf },
        { "frexpf", (uintptr_t)&frexpf },
        { "fmod", (uintptr_t)&fmod },
        { "fmodf", (uintptr_t)&fmodf },
        { "frexp", (uintptr_t)&frexp },
        { "ldexp", (uintptr_t)&ldexp },
        { "ldexpf", (uintptr_t)&ldexpf },
        { "log", (uintptr_t)&log },
        { "log10", (uintptr_t)&log10 },
        { "log10f", (uintptr_t)&log10f },
        { "logf", (uintptr_t)&logf },
        { "lrint", (uintptr_t)&lrint },
        { "lrintf", (uintptr_t)&lrintf },
        { "lround", (uintptr_t)&lround },
        { "lroundf", (uintptr_t)&lroundf },
        { "modf", (uintptr_t)&modf },
        { "pow", (uintptr_t)&pow },
        { "powf", (uintptr_t)&powf },
        { "rint", (uintptr_t)&rint },
        { "rintf", (uintptr_t)&rintf },
        { "round", (uintptr_t)&round },
        { "roundf", (uintptr_t)&roundf },
        { "scalbn", (uintptr_t)&scalbn },
        { "scalbnf", (uintptr_t)&scalbnf },
        { "sin", (uintptr_t)&sin },
        { "sincos", (uintptr_t)&sincos },
        { "sincosf", (uintptr_t)&sincosf },
        { "sinf", (uintptr_t)&sinf },
        { "sinh", (uintptr_t)&sinh },
        { "sinhf", (uintptr_t)&sinhf },
        { "sqrt", (uintptr_t)&sqrt },
        { "sqrtf", (uintptr_t)&sqrtf },
        { "tan", (uintptr_t)&tan },
        { "tanf", (uintptr_t)&tanf },
        { "tanh", (uintptr_t)&tanh },
        { "trunc", (uintptr_t)&trunc },
        { "truncf", (uintptr_t)&truncf },


        // Sockets
        { "accept", (uintptr_t)&accept },
        { "bind", (uintptr_t)&bind },
        { "connect", (uintptr_t)&gangstar_profile_connect },
        { "freeaddrinfo", (uintptr_t)&freeaddrinfo },
        { "gai_strerror", (uintptr_t)&ret0 },
        { "getaddrinfo", (uintptr_t)&gangstar_profile_getaddrinfo },
        { "gethostbyaddr", (uintptr_t)&gethostbyaddr },
        { "gethostbyname", (uintptr_t)&gethostbyname },
        { "gethostname", (uintptr_t)&gethostname },
        { "getpeername", (uintptr_t)&getpeername },
        { "getservbyname", (uintptr_t)&getservbyname },
        { "getsockname", (uintptr_t)&getsockname },
        { "getsockopt", (uintptr_t)&getsockopt },
        { "inet_aton", (uintptr_t)&inet_aton },
        { "inet_pton", (uintptr_t)&inet_pton },
        { "inet_ntoa", (uintptr_t)&inet_ntoa },
        { "inet_ntop", (uintptr_t)&inet_ntop },
        { "listen", (uintptr_t)&listen },
        { "poll", (uintptr_t)&gangstar_profile_poll },
        { "recv", (uintptr_t)&gangstar_profile_recv },
        { "recvfrom", (uintptr_t)&recvfrom },
        { "recvmsg", (uintptr_t)&recvmsg },
        { "select", (uintptr_t)&gangstar_profile_select },
        { "send", (uintptr_t)&send },
        { "sendmsg", (uintptr_t)&sendmsg },
        { "sendto", (uintptr_t)&sendto },
        { "setsockopt", (uintptr_t)&setsockopt },
        { "shutdown", (uintptr_t)&shutdown },
        { "socket", (uintptr_t)&socket },


        // Memory
        { "calloc", (uintptr_t)&gangstar_calloc },
        { "free", (uintptr_t)&gangstar_free },
        { "malloc", (uintptr_t)&gangstar_malloc },
        { "memalign", (uintptr_t)&memalign },
        { "memcmp", (uintptr_t)&memcmp },
        { "memcpy", (uintptr_t)&RIO_MEMCPY },
        { "memmem", (uintptr_t)&memmem },
        { "memmove", (uintptr_t)&memmove },
        { "memset", (uintptr_t)&memset },
        { "mmap", (uintptr_t)&mmap },
        { "mprotect", (uintptr_t)&mprotect_soloader },
        { "__mmap2", (uintptr_t)&mmap },
        { "munmap", (uintptr_t)&munmap },
        { "realloc", (uintptr_t)&gangstar_realloc },
        { "valloc", (uintptr_t)&valloc_soloader },


        // IO
        { "close", (uintptr_t)&close_soloader },
        { "closedir", (uintptr_t)&closedir_soloader },
        { "execv", (uintptr_t)&ret0 },
        { "fclose", (uintptr_t)&fclose_soloader },
        { "fcntl", (uintptr_t)&fcntl_soloader },
        { "fopen", (uintptr_t)&gangstar_profile_fopen },
        { "fstat", (uintptr_t)&gangstar_profile_fstat },
        { "fsync", (uintptr_t)&fsync_soloader },
        { "ioctl", (uintptr_t)&ioctl_soloader },
        { "__open_2", (uintptr_t)&open_soloader },
        { "open", (uintptr_t)&open_soloader },
        { "opendir", (uintptr_t)&opendir_soloader },
        { "readdir", (uintptr_t)&readdir_soloader },
        { "readdir_r", (uintptr_t)&readdir_r_soloader },
        { "stat", (uintptr_t)&gangstar_profile_stat },
        { "utime", (uintptr_t)&utime },

        #ifdef USE_SCELIBC_IO
            { "fdopen", (uintptr_t)&sceLibcBridge_fdopen },
            { "feof", (uintptr_t)&sceLibcBridge_feof },
            { "ferror", (uintptr_t)&sceLibcBridge_ferror },
            { "fflush", (uintptr_t)&sceLibcBridge_fflush },
            { "fgetc", (uintptr_t)&sceLibcBridge_fgetc },
            { "fgetpos", (uintptr_t)&sceLibcBridge_fgetpos },
            { "fgets", (uintptr_t)&sceLibcBridge_fgets },
            { "fileno", (uintptr_t)&sceLibcBridge_fileno },
            { "fputc", (uintptr_t)&sceLibcBridge_fputc },
            { "fputs", (uintptr_t)&sceLibcBridge_fputs },
            { "fread", (uintptr_t)&fread_soloader },
            { "freopen", (uintptr_t)&sceLibcBridge_freopen },
            { "fseek", (uintptr_t)&sceLibcBridge_fseek },
            { "fsetpos", (uintptr_t)&sceLibcBridge_fsetpos },
            { "ftell", (uintptr_t)&sceLibcBridge_ftell },
            { "fwide", (uintptr_t)&sceLibcBridge_fwide },
            { "fwrite", (uintptr_t)&sceLibcBridge_fwrite },
            { "getc", (uintptr_t)&sceLibcBridge_getc },
            { "getwc", (uintptr_t)&sceLibcBridge_getwc },
            { "putc", (uintptr_t)&sceLibcBridge_putc },
            { "putchar", (uintptr_t)&sceLibcBridge_putchar },
            { "puts", (uintptr_t)&sceLibcBridge_puts },
            { "putwc", (uintptr_t)&sceLibcBridge_putwc },
            { "setvbuf", (uintptr_t)&sceLibcBridge_setvbuf },
            { "ungetc", (uintptr_t)&sceLibcBridge_ungetc },
            { "ungetwc", (uintptr_t)&sceLibcBridge_ungetwc },
        #else
            { "fdopen", (uintptr_t)&gangstar_archive_fdopen },
            { "feof", (uintptr_t)&feof },
            { "ferror", (uintptr_t)&ferror },
            { "fflush", (uintptr_t)&fflush },
            { "fgetc", (uintptr_t)&fgetc },
            { "fgetpos", (uintptr_t)&fgetpos },
            { "fgets", (uintptr_t)&fgets },
            { "fileno", (uintptr_t)&gangstar_archive_fileno },
            { "fputc", (uintptr_t)&fputc },
            { "fputs", (uintptr_t)&fputs },
            { "fread", (uintptr_t)&fread_soloader },
            { "freopen", (uintptr_t)&freopen },
            { "fseek", (uintptr_t)&gangstar_profile_fseek },
            { "fsetpos", (uintptr_t)&fsetpos },
            { "ftell", (uintptr_t)&gangstar_audio_ftell },
            { "fwide", (uintptr_t)&fwide },
            { "fwrite", (uintptr_t)&fwrite },
            { "getc", (uintptr_t)&getc },
            { "getwc", (uintptr_t)&getwc },
            { "putc", (uintptr_t)&putc },
            { "putchar", (uintptr_t)&putchar },
            { "puts", (uintptr_t)&puts },
            { "putwc", (uintptr_t)&putwc },
            { "setvbuf", (uintptr_t)&setvbuf },
            { "ungetc", (uintptr_t)&ungetc },
            { "ungetwc", (uintptr_t)&ungetwc },
        #endif

        { "access", (uintptr_t)&gangstar_profile_access },
        { "basename", (uintptr_t)&basename },
        { "chdir", (uintptr_t)&chdir },
        { "chmod", (uintptr_t)&chmod },
        { "dup", (uintptr_t)&dup },
        { "fseeko", (uintptr_t)&gangstar_audio_fseeko }, // TODO: wrap normal fseek for SceLibc version?
        { "ftello", (uintptr_t)&gangstar_audio_ftello },
        { "ftruncate", (uintptr_t)&ftruncate },
        { "getcwd", (uintptr_t)&getcwd },
        { "lseek", (uintptr_t)&gangstar_audio_lseek },
        { "lseek64", (uintptr_t)&ret0 }, // TODO: implement or stub with warning
        { "lstat", (uintptr_t)&lstat },
        { "mkdir", (uintptr_t)&gangstar_index_mkdir },
        { "pipe", (uintptr_t)&pipe },
        { "read", (uintptr_t)&read_soloader },
        { "realpath", (uintptr_t)&realpath },
        { "remove", (uintptr_t)&gangstar_index_remove },
        { "rename", (uintptr_t)&gangstar_index_rename },
        { "rewind", (uintptr_t)&rewind },
        { "rmdir", (uintptr_t)&gangstar_index_rmdir },
        { "truncate", (uintptr_t)&truncate },
        { "unlink", (uintptr_t)&gangstar_index_unlink },
        { "write", (uintptr_t)&write },


        // *printf, *scanf
        { "snprintf", (uintptr_t)&snprintf },
        { "sprintf", (uintptr_t)&sprintf },
        { "vasprintf", (uintptr_t)&vasprintf },
        { "vprintf", (uintptr_t)&vprintf },
        { "vsnprintf", (uintptr_t)&vsnprintf },
        { "vsprintf", (uintptr_t)&vsprintf },
        { "vsscanf", (uintptr_t)&vsscanf },
        { "vswprintf", (uintptr_t)&vswprintf },
        { "printf", (uintptr_t)&sceClibPrintf },
        { "swprintf", (uintptr_t)&swprintf },

        #ifdef USE_SCELIBC_IO
            { "fprintf", (uintptr_t)&sceLibcBridge_fprintf },
            { "fscanf", (uintptr_t)&sceLibcBridge_fscanf },
            { "sscanf", (uintptr_t)&sceLibcBridge_sscanf },
            { "vfprintf", (uintptr_t)&sceLibcBridge_vfprintf },
        #else
            { "fprintf", (uintptr_t)&fprintf },
            { "fscanf", (uintptr_t)&fscanf },
            { "sscanf", (uintptr_t)&sscanf },
            { "vfprintf", (uintptr_t)&vfprintf },
        #endif


        // EGL
        { "eglBindAPI", (uintptr_t)&eglBindAPI },
        { "eglChooseConfig", (uintptr_t)&eglChooseConfig },
        { "eglCreateContext", (uintptr_t)&eglCreateContext },
        { "eglCreateWindowSurface", (uintptr_t)&eglCreateWindowSurface },
        { "eglDestroyContext", (uintptr_t)&eglDestroyContext },
        { "eglDestroySurface", (uintptr_t)&eglDestroySurface },
        { "eglGetConfigAttrib", (uintptr_t)&eglGetConfigAttrib },
        { "eglGetConfigs", (uintptr_t)&eglGetConfigs },
        { "eglGetCurrentContext", (uintptr_t)&eglGetCurrentContext },
        { "eglGetDisplay", (uintptr_t)&eglGetDisplay },
        { "eglGetError", (uintptr_t)&eglGetError },
        { "eglGetProcAddress", (uintptr_t)&gangstar_egl_get_proc_address },
        { "eglInitialize", (uintptr_t)&eglInitialize },
        { "eglMakeCurrent", (uintptr_t)&eglMakeCurrent },
        { "eglQueryContext", (uintptr_t)&eglQueryContext },
        { "eglQueryString", (uintptr_t)&eglQueryString },
        { "eglQuerySurface", (uintptr_t)&eglQuerySurface },
        { "eglSwapBuffers", (uintptr_t)&eglSwapBuffers },
        { "eglTerminate", (uintptr_t)&eglTerminate },


        // OpenGL
        { "glActiveTexture", (uintptr_t)&glActiveTexture },
        { "glAlphaFunc", (uintptr_t)&glAlphaFunc },
        { "glAlphaFuncx", (uintptr_t)&glAlphaFuncx },
        { "glAttachShader", (uintptr_t)&glAttachShader },
        { "glBindAttribLocation", (uintptr_t)&glBindAttribLocation },
        { "glBindBuffer", (uintptr_t)&glBindBuffer },
        { "glBindFramebuffer", (uintptr_t)&glBindFramebuffer },
        { "glBindFramebufferOES", (uintptr_t)&glBindFramebuffer },
        { "glBindRenderbuffer", (uintptr_t)&glBindRenderbuffer },
        { "glBindRenderbufferOES", (uintptr_t)&glBindRenderbuffer },
        { "glBindTexture", (uintptr_t)&glBindTexture },
        { "glBlendColor", (uintptr_t)&ret0 },
        { "glBlendEquation", (uintptr_t)&glBlendEquation },
        { "glBlendEquationOES", (uintptr_t)&glBlendEquation },
        { "glBlendEquationSeparate", (uintptr_t)&glBlendEquationSeparate },
        { "glBlendEquationSeparateOES", (uintptr_t)&glBlendEquationSeparate },
        { "glBlendFunc", (uintptr_t)&glBlendFunc },
        { "glBlendFuncSeparate", (uintptr_t)&glBlendFuncSeparate },
        { "glBlendFuncSeparateOES", (uintptr_t)&glBlendFuncSeparate },
        { "glBufferData", (uintptr_t)&glBufferData },
        { "glBufferSubData", (uintptr_t)&glBufferSubData },
        { "glCheckFramebufferStatus", (uintptr_t)&glCheckFramebufferStatus },
        { "glCheckFramebufferStatusOES", (uintptr_t)&glCheckFramebufferStatus },
        { "glClear", (uintptr_t)&glClear },
        { "glClearColor", (uintptr_t)&glClearColor },
        { "glClearColorx", (uintptr_t)&glClearColorx },
        { "glClearDepthf", (uintptr_t)&glClearDepthf },
        { "glClearDepthx", (uintptr_t)&glClearDepthx },
        { "glClearStencil", (uintptr_t)&glClearStencil },
        { "glClientActiveTexture", (uintptr_t)&glClientActiveTexture },
        { "glClipPlanef", (uintptr_t)&glClipPlanef },
        { "glClipPlanex", (uintptr_t)&glClipPlanex },
        { "glColor4f", (uintptr_t)&glColor4f },
        { "glColor4ub", (uintptr_t)&glColor4ub },
        { "glColor4x", (uintptr_t)&glColor4x },
        { "glColorMask", (uintptr_t)&glColorMask },
        { "glColorPointer", (uintptr_t)&glColorPointer },
        { "glCompileShader", (uintptr_t)&glCompileShader_soloader },
        { "glCompressedTexImage2D", (uintptr_t)&gangstar_compressed_tex_image },
        { "glCompressedTexSubImage2D", (uintptr_t)&ret0 },
        { "glCopyTexImage2D", (uintptr_t)&glCopyTexImage2D },
        { "glCopyTexSubImage2D", (uintptr_t)&glCopyTexSubImage2D },
        { "glCreateProgram", (uintptr_t)&glCreateProgram },
        { "glCreateShader", (uintptr_t)&glCreateShader },
        { "glCullFace", (uintptr_t)&glCullFace },
        { "glCurrentPaletteMatrixOES", (uintptr_t)&ret0 },
        { "glDeleteBuffers", (uintptr_t)&glDeleteBuffers },
        { "glDeleteFramebuffers", (uintptr_t)&glDeleteFramebuffers },
        { "glDeleteFramebuffersOES", (uintptr_t)&glDeleteFramebuffers },
        { "glDeleteProgram", (uintptr_t)&glDeleteProgram },
        { "glDeleteRenderbuffers", (uintptr_t)&glDeleteRenderbuffers },
        { "glDeleteRenderbuffersOES", (uintptr_t)&glDeleteRenderbuffers },
        { "glDeleteShader", (uintptr_t)&glDeleteShader },
        { "glDeleteTextures", (uintptr_t)&RIO_DELETE_TEXTURES },
        { "glDepthFunc", (uintptr_t)&glDepthFunc },
        { "glDepthMask", (uintptr_t)&glDepthMask },
        { "glDepthRangef", (uintptr_t)&glDepthRangef },
        { "glDepthRangex", (uintptr_t)&glDepthRangex },
        { "glDetachShader", (uintptr_t)&ret0 },
        { "glDisable", (uintptr_t)&glDisable },
        { "glDisableClientState", (uintptr_t)&glDisableClientState },
        { "glDisableVertexAttribArray", (uintptr_t)&glDisableVertexAttribArray },
        { "glDrawArrays", (uintptr_t)&glDrawArrays_soloader },
        { "glDrawElements", (uintptr_t)&glDrawElements_soloader },
        { "glDrawTexfOES", (uintptr_t)&ret0 },
        { "glDrawTexfvOES", (uintptr_t)&ret0 },
        { "glDrawTexiOES", (uintptr_t)&ret0 },
        { "glDrawTexivOES", (uintptr_t)&ret0 },
        { "glDrawTexsOES", (uintptr_t)&ret0 },
        { "glDrawTexsvOES", (uintptr_t)&ret0 },
        { "glDrawTexxOES", (uintptr_t)&ret0 },
        { "glDrawTexxvOES", (uintptr_t)&ret0 },
        { "glEGLImageTargetRenderbufferStorageOES", (uintptr_t)&ret0 },
        { "glEGLImageTargetTexture2DOES", (uintptr_t)&ret0 },
        { "glEnable", (uintptr_t)&glEnable },
        { "glEnableClientState", (uintptr_t)&glEnableClientState },
        { "glEnableVertexAttribArray", (uintptr_t)&glEnableVertexAttribArray },
        { "glFinish", (uintptr_t)&glFinish },
        { "glFlush", (uintptr_t)&RIO_FLUSH },
        { "glFogf", (uintptr_t)&glFogf },
        { "glFogfv", (uintptr_t)&glFogfv },
        { "glFogx", (uintptr_t)&glFogx },
        { "glFogxv", (uintptr_t)&glFogxv },
        { "glFramebufferRenderbuffer", (uintptr_t)&glFramebufferRenderbuffer },
        { "glFramebufferRenderbufferOES", (uintptr_t)&glFramebufferRenderbuffer },
        { "glFramebufferTexture2D", (uintptr_t)&glFramebufferTexture2D },
        { "glFramebufferTexture2DOES", (uintptr_t)&glFramebufferTexture2D },
        { "glFrontFace", (uintptr_t)&glFrontFace },
        { "glFrustumf", (uintptr_t)&glFrustumf },
        { "glFrustumx", (uintptr_t)&glFrustumx },
        { "glGenBuffers", (uintptr_t)&glGenBuffers },
        { "glGenerateMipmap", (uintptr_t)&gangstar_generate_mipmap },
        { "glGenerateMipmapOES", (uintptr_t)&gangstar_generate_mipmap },
        { "glGenFramebuffers", (uintptr_t)&glGenFramebuffers },
        { "glGenFramebuffersOES", (uintptr_t)&glGenFramebuffers },
        { "glGenRenderbuffers", (uintptr_t)&glGenRenderbuffers },
        { "glGenRenderbuffersOES", (uintptr_t)&glGenRenderbuffers },
        { "glGenTextures", (uintptr_t)&glGenTextures },
        { "glGetActiveAttrib", (uintptr_t)&glGetActiveAttrib },
        { "glGetActiveUniform", (uintptr_t)&glGetActiveUniform },
        { "glGetAttribLocation", (uintptr_t)&glGetAttribLocation },
        { "glGetBooleanv", (uintptr_t)&glGetBooleanv },
        { "glGetBufferParameteriv", (uintptr_t)&glGetBufferParameteriv },
        { "glGetBufferPointervOES", (uintptr_t)&ret0 },
        { "glGetClipPlanef", (uintptr_t)&ret0 },
        { "glGetClipPlanex", (uintptr_t)&ret0 },
        { "glGetError", (uintptr_t)&glGetError },
        { "glGetFixedv", (uintptr_t)&ret0 },
        { "glGetFloatv", (uintptr_t)&glGetFloatv },
        { "glGetFramebufferAttachmentParameterivOES", (uintptr_t)&glGetFramebufferAttachmentParameteriv },
        { "glGetIntegerv", (uintptr_t)&glGetIntegerv },
        { "glGetLightfv", (uintptr_t)&ret0 },
        { "glGetLightxv", (uintptr_t)&ret0 },
        { "glGetMaterialfv", (uintptr_t)&ret0 },
        { "glGetMaterialxv", (uintptr_t)&ret0 },
        { "glGetPointerv", (uintptr_t)&ret0 },
        { "glGetRenderbufferParameterivOES", (uintptr_t)&ret0 },
        { "glGetProgramInfoLog", (uintptr_t)&glGetProgramInfoLog },
        { "glGetProgramiv", (uintptr_t)&glGetProgramiv },
        { "glGetShaderInfoLog", (uintptr_t)&glGetShaderInfoLog },
        { "glGetShaderSource", (uintptr_t)&glGetShaderSource },
        { "glGetShaderiv", (uintptr_t)&glGetShaderiv },
        { "glGetString", (uintptr_t)&glGetString },
        { "glGetTexEnvfv", (uintptr_t)&ret0 },
        { "glGetTexEnviv", (uintptr_t)&glGetTexEnviv },
        { "glGetTexEnvxv", (uintptr_t)&ret0 },
        { "glGetTexGenfvOES", (uintptr_t)&ret0 },
        { "glGetTexGenivOES", (uintptr_t)&ret0 },
        { "glGetTexGenxvOES", (uintptr_t)&ret0 },
        { "glGetTexParameterfv", (uintptr_t)&ret0 },
        { "glGetTexParameteriv", (uintptr_t)&ret0 },
        { "glGetTexParameterxv", (uintptr_t)&ret0 },
        { "glGetUniformLocation", (uintptr_t)&glGetUniformLocation_soloader },
        { "glHint", (uintptr_t)&glHint },
        { "glIsBuffer", (uintptr_t)&ret0 },
        { "glIsRenderbuffer", (uintptr_t)&glIsRenderbuffer },
        { "glIsEnabled", (uintptr_t)&glIsEnabled },
        { "glIsFramebufferOES", (uintptr_t)&glIsFramebuffer },
        { "glIsRenderbufferOES", (uintptr_t)&glIsRenderbuffer },
        { "glIsTexture", (uintptr_t)&glIsTexture },
        { "glLightf", (uintptr_t)&ret0 },
        { "glLightfv", (uintptr_t)&glLightfv },
        { "glLightModelf", (uintptr_t)&ret0 },
        { "glLightModelfv", (uintptr_t)&glLightModelfv },
        { "glLightModelx", (uintptr_t)&ret0 },
        { "glLightModelxv", (uintptr_t)&glLightModelxv },
        { "glLightx", (uintptr_t)&ret0 },
        { "glLightxv", (uintptr_t)&glLightxv },
        { "glLineWidth", (uintptr_t)&glLineWidth },
        { "glLineWidthx", (uintptr_t)&glLineWidthx },
        { "glLinkProgram", (uintptr_t)&glLinkProgram_soloader },
        { "glLoadIdentity", (uintptr_t)&glLoadIdentity },
        { "glLoadMatrixf", (uintptr_t)&glLoadMatrixf },
        { "glLoadMatrixx", (uintptr_t)&glLoadMatrixx },
        { "glLoadPaletteFromModelViewMatrixOES", (uintptr_t)&ret0 },
        { "glLogicOp", (uintptr_t)&ret0 },
        { "glMapBuffer", (uintptr_t)&glMapBuffer },
        { "glMapBufferOES", (uintptr_t)&glMapBuffer },
        { "glMaterialf", (uintptr_t)&glMaterialf },
        { "glMaterialfv", (uintptr_t)&glMaterialfv },
        { "glMaterialx", (uintptr_t)&glMaterialx },
        { "glMaterialxv", (uintptr_t)&glMaterialxv },
        { "glMatrixIndexPointerOES", (uintptr_t)&ret0 },
        { "glMatrixMode", (uintptr_t)&glMatrixMode },
        { "glMultiTexCoord4f", (uintptr_t)&ret0 },
        { "glMultiTexCoord4x", (uintptr_t)&ret0},
        { "glMultMatrixf", (uintptr_t)&glMultMatrixf },
        { "glMultMatrixx", (uintptr_t)&glMultMatrixx },
        { "glNormal3f", (uintptr_t)&glNormal3f },
        { "glNormal3x", (uintptr_t)&glNormal3x },
        { "glNormalPointer", (uintptr_t)&glNormalPointer },
        { "glOrthof", (uintptr_t)&glOrthof },
        { "glOrthox", (uintptr_t)&glOrthox },
        { "glPixelStorei", (uintptr_t)&glPixelStorei },
        { "glPointParameterf", (uintptr_t)&ret0 },
        { "glPointParameterfv", (uintptr_t)&ret0 },
        { "glPointParameterx", (uintptr_t)&ret0 },
        { "glPointParameterxv", (uintptr_t)&ret0 },
        { "glPointSize", (uintptr_t)&glPointSize },
        { "glPointSizePointerOES", (uintptr_t)&ret0 },
        { "glPointSizex", (uintptr_t)&glPointSizex },
        { "glPolygonOffset", (uintptr_t)&glPolygonOffset },
        { "glPolygonOffsetx", (uintptr_t)&glPolygonOffsetx },
        { "glPopMatrix", (uintptr_t)&glPopMatrix },
        { "glPushMatrix", (uintptr_t)&glPushMatrix },
        { "glQueryMatrixxOES", (uintptr_t)&ret0 },
        { "glReadPixels", (uintptr_t)&glReadPixels },
        { "glRenderbufferStorage", (uintptr_t)&glRenderbufferStorage },
        { "glRenderbufferStorageOES", (uintptr_t)&glRenderbufferStorage },
        { "glRotatef", (uintptr_t)&glRotatef },
        { "glRotatex", (uintptr_t)&glRotatex },
        { "glSampleCoverage", (uintptr_t)&ret0 },
        { "glSampleCoveragex", (uintptr_t)&ret0 },
        { "glScalef", (uintptr_t)&glScalef },
        { "glScalex", (uintptr_t)&glScalex },
        { "glScissor", (uintptr_t)&glScissor },
        { "glShadeModel", (uintptr_t)&glShadeModel },
        { "glShaderSource", (uintptr_t)&glShaderSource_soloader },
        { "glStencilFunc", (uintptr_t)&glStencilFunc },
        { "glStencilFuncSeparate", (uintptr_t)&glStencilFuncSeparate },
        { "glStencilMask", (uintptr_t)&glStencilMask },
        { "glStencilOp", (uintptr_t)&glStencilOp },
        { "glStencilOpSeparate", (uintptr_t)&glStencilOpSeparate },
        { "glTexCoordPointer", (uintptr_t)&glTexCoordPointer },
        { "glTexEnvf", (uintptr_t)&glTexEnvf },
        { "glTexEnvfv", (uintptr_t)&glTexEnvfv },
        { "glTexEnvi", (uintptr_t)&glTexEnvi },
        { "glTexEnviv", (uintptr_t)&ret0 },
        { "glTexEnvx", (uintptr_t)&glTexEnvx },
        { "glTexEnvxv", (uintptr_t)&glTexEnvxv },
        { "glTexGenfOES", (uintptr_t)&ret0 },
        { "glTexGenfvOES", (uintptr_t)&ret0 },
        { "glTexGeniOES", (uintptr_t)&ret0 },
        { "glTexGenivOES", (uintptr_t)&ret0 },
        { "glTexGenxOES", (uintptr_t)&ret0 },
        { "glTexGenxvOES", (uintptr_t)&ret0 },
        { "glTexImage2D", (uintptr_t)&gangstar_tex_image },
        { "glTexParameterf", (uintptr_t)&glTexParameterf },
        { "glTexParameterfv", (uintptr_t)&ret0 },
        { "glTexParameteri", (uintptr_t)&glTexParameteri },
        { "glTexParameteriv", (uintptr_t)&glTexParameteriv },
        { "glTexParameterx", (uintptr_t)&glTexParameterx },
        { "glTexParameterxv", (uintptr_t)&ret0 },
        { "glTexSubImage2D", (uintptr_t)&gangstar_tex_sub_image },
        { "glTexImage3DOES", (uintptr_t)&gangstar_gl_tex_image_3d },
        { "glTexSubImage3DOES", (uintptr_t)&gangstar_gl_tex_sub_image_3d },
        { "glCompressedTexImage3DOES", (uintptr_t)&gangstar_gl_compressed_tex_image_3d },
        { "glCompressedTexSubImage3DOES", (uintptr_t)&gangstar_gl_compressed_tex_sub_image_3d },
        { "glTranslatef", (uintptr_t)&glTranslatef },
        { "glTranslatex", (uintptr_t)&glTranslatex },
        { "glUniform1f", (uintptr_t)&glUniform1f },
        { "glUniform1fv", (uintptr_t)&glUniform1fv },
        { "glUniform1i", (uintptr_t)&glUniform1i_soloader },
        { "glUniform1iv", (uintptr_t)&glUniform1iv },
        { "glUniform2i", (uintptr_t)&glUniform2i },
        { "glUniform2f", (uintptr_t)&glUniform2f },
        { "glUniform2fv", (uintptr_t)&glUniform2fv },
        { "glUniform2iv", (uintptr_t)&glUniform2iv },
        { "glUniform3i", (uintptr_t)&glUniform3i },
        { "glUniform3f", (uintptr_t)&glUniform3f },
        { "glUniform3fv", (uintptr_t)&glUniform3fv },
        { "glUniform3iv", (uintptr_t)&glUniform3iv },
        { "glUniform4i", (uintptr_t)&glUniform4i },
        { "glUniform4f", (uintptr_t)&glUniform4f_soloader },
        { "glUniform4fv", (uintptr_t)&glUniform4fv_soloader },
        { "glUniform4iv", (uintptr_t)&glUniform4iv },
        { "glUniformMatrix2fv", (uintptr_t)&glUniformMatrix2fv },
        { "glUniformMatrix3fv", (uintptr_t)&glUniformMatrix3fv },
        { "glUniformMatrix4fv", (uintptr_t)&glUniformMatrix4fv_soloader },
        { "glUnmapBuffer", (uintptr_t)&glUnmapBuffer },
        { "glUnmapBufferOES", (uintptr_t)&glUnmapBuffer },
        { "glUseProgram", (uintptr_t)&glUseProgram },
        { "glValidateProgram", (uintptr_t)&ret0 },
        { "glVertexAttrib4f", (uintptr_t)&glVertexAttrib4f },
        { "glVertexAttrib4fv", (uintptr_t)&glVertexAttrib4fv },
        { "glVertexAttribPointer", (uintptr_t)&RIO_ATTRIB_POINTER },
        { "glVertexPointer", (uintptr_t)&glVertexPointer },
        { "glViewport", (uintptr_t)&glViewport },
        { "glWeightPointerOES", (uintptr_t)&ret0 },


        // OpenSLES
        { "SL_IID_ENGINE", (uintptr_t)&SL_IID_ENGINE },
        { "SL_IID_ANDROIDSIMPLEBUFFERQUEUE", (uintptr_t)&SL_IID_ANDROIDSIMPLEBUFFERQUEUE },
        { "SL_IID_BUFFERQUEUE", (uintptr_t)&SL_IID_BUFFERQUEUE },
        { "SL_IID_METADATAEXTRACTION", (uintptr_t)&SL_IID_METADATAEXTRACTION },
        { "SL_IID_PITCH", (uintptr_t)&SL_IID_PITCH },
        { "SL_IID_PLAY", (uintptr_t)&SL_IID_PLAY },
        { "SL_IID_PREFETCHSTATUS", (uintptr_t)&SL_IID_PREFETCHSTATUS },
        { "SL_IID_SEEK", (uintptr_t)&SL_IID_SEEK },
        { "SL_IID_VOLUME", (uintptr_t)&SL_IID_VOLUME },
        { "slCreateEngine", (uintptr_t)&slCreateEngine },


        // Pthread
        { "pthread_attr_destroy", (uintptr_t)&pthread_attr_destroy_soloader },
        { "pthread_attr_init", (uintptr_t) &pthread_attr_init_soloader },
        { "pthread_attr_setdetachstate", (uintptr_t) &pthread_attr_setdetachstate_soloader },
        { "pthread_attr_setstacksize", (uintptr_t) &pthread_attr_setstacksize_soloader },
        { "pthread_attr_setstack", (uintptr_t) &pthread_attr_setstack_soloader },
        { "pthread_attr_setschedparam", (uintptr_t) &ret0 },

        { "pthread_cond_broadcast", (uintptr_t) &pthread_cond_broadcast_soloader },
        { "pthread_cond_destroy", (uintptr_t) &pthread_cond_destroy_soloader },
        { "pthread_cond_init", (uintptr_t) &pthread_cond_init_soloader },
        { "pthread_cond_signal", (uintptr_t) &pthread_cond_signal_soloader },
        { "pthread_cond_timedwait", (uintptr_t) &pthread_cond_timedwait_soloader },
        { "pthread_cond_wait", (uintptr_t) &pthread_cond_wait_soloader },

        { "pthread_create", (uintptr_t) &pthread_create_soloader },
        { "pthread_detach", (uintptr_t) &pthread_detach_soloader },
        { "pthread_equal", (uintptr_t) &pthread_equal_soloader },
        { "pthread_exit", (uintptr_t)&pthread_exit },
        { "pthread_getschedparam", (uintptr_t) &pthread_getschedparam_soloader },
        { "pthread_getspecific", (uintptr_t)&pthread_getspecific },
        { "pthread_join", (uintptr_t) &pthread_join_soloader },
        { "pthread_key_create", (uintptr_t)&pthread_key_create },
        { "pthread_key_delete", (uintptr_t)&pthread_key_delete },
        { "pthread_kill", (uintptr_t)&pthread_kill_soloader },

        { "pthread_mutex_destroy", (uintptr_t) &pthread_mutex_destroy_soloader },
        { "pthread_mutex_init", (uintptr_t) &pthread_mutex_init_soloader },
        { "pthread_mutex_lock", (uintptr_t) &pthread_mutex_lock_soloader },
        { "pthread_mutex_trylock", (uintptr_t) &pthread_mutex_trylock_soloader },
        { "pthread_mutex_unlock", (uintptr_t) &pthread_mutex_unlock_soloader },
        { "pthread_mutexattr_destroy", (uintptr_t) &pthread_mutexattr_destroy_soloader },
        { "pthread_mutexattr_init", (uintptr_t) &pthread_mutexattr_init_soloader },
        { "pthread_mutexattr_settype", (uintptr_t) &pthread_mutexattr_settype_soloader },
        { "pthread_mutexattr_setpshared", (uintptr_t) &ret0 },
        { "pthread_once", (uintptr_t)&pthread_once_soloader },

        { "pthread_self", (uintptr_t) &pthread_self_soloader },
        { "pthread_setname_np", (uintptr_t) &pthread_setname_np_soloader },
        { "pthread_setschedparam", (uintptr_t) &pthread_setschedparam_soloader },
        { "pthread_setspecific", (uintptr_t)&pthread_setspecific },
        { "pthread_sigmask", (uintptr_t)&ret0 },

        { "sem_destroy", (uintptr_t) &sem_destroy_soloader },
        { "sem_getvalue", (uintptr_t) &sem_getvalue_soloader },
        { "sem_init", (uintptr_t) &sem_init_soloader },
        { "sem_post", (uintptr_t) &sem_post_soloader },
        { "sem_timedwait", (uintptr_t) &sem_timedwait_soloader },
        { "sem_trywait", (uintptr_t) &sem_trywait_soloader },
        { "sem_wait", (uintptr_t) &sem_wait_soloader },

        { "sched_get_priority_max", (uintptr_t)&sched_get_priority_max },
        { "sched_get_priority_min", (uintptr_t)&sched_get_priority_min },
        { "sched_yield", (uintptr_t)&sched_yield },


        // wchar, wctype
        { "btowc", (uintptr_t)&btowc },
        { "iswalpha", (uintptr_t)&iswalpha },
        { "iswcntrl", (uintptr_t)&iswcntrl },
        { "iswctype", (uintptr_t)&iswctype },
        { "iswdigit", (uintptr_t)&iswdigit },
        { "iswdigit", (uintptr_t)&iswdigit },
        { "iswlower", (uintptr_t)&iswlower },
        { "iswprint", (uintptr_t)&iswprint },
        { "iswpunct", (uintptr_t)&iswpunct },
        { "iswspace", (uintptr_t)&iswspace },
        { "iswupper", (uintptr_t)&iswupper },
        { "iswxdigit", (uintptr_t)&iswxdigit },
        { "mbrlen", (uintptr_t)&mbrlen },
        { "mbrtowc", (uintptr_t)&mbrtowc },
        { "mbsnrtowcs", (uintptr_t)&mbsnrtowcs },
        { "mbsrtowcs", (uintptr_t)&mbsrtowcs },
        { "mbstowcs", (uintptr_t)&mbstowcs },
        { "mbtowc", (uintptr_t)&mbtowc },
        { "towlower", (uintptr_t)&towlower },
        { "towupper", (uintptr_t)&towupper },
        { "wcrtomb", (uintptr_t)&wcrtomb },
        { "wcscasecmp", (uintptr_t)&wcscasecmp },
        { "wcscmp", (uintptr_t)&wcscmp },
        { "wcscoll", (uintptr_t)&wcscoll },
        { "wcscpy", (uintptr_t)&wcscpy },
        { "wcsftime", (uintptr_t)&wcsftime },
        { "wcslcat", (uintptr_t)&wcslcat },
        { "wcslcpy", (uintptr_t)&wcslcpy },
        { "wcslen", (uintptr_t)&wcslen },
        { "wcsncasecmp", (uintptr_t)&wcsncasecmp },
        { "wcsncmp", (uintptr_t)&wcsncmp },
        { "wcsncpy", (uintptr_t)&wcsncpy },
        { "wcsnlen", (uintptr_t)&wcsnlen },
        { "wcsnrtombs", (uintptr_t)&wcsnrtombs },
        { "wcsstr", (uintptr_t)&wcsstr },
        { "wcstod", (uintptr_t)&wcstod },
        { "wcstof", (uintptr_t)&wcstof },
        { "wcstol", (uintptr_t)&wcstol },
        { "wcstoll", (uintptr_t)&wcstoll },
        { "wcstombs", (uintptr_t)&wcstombs },
        { "wcstoul", (uintptr_t)&wcstoul },
        { "wcstoull", (uintptr_t)&wcstoull },
        { "wcsxfrm", (uintptr_t)&wcsxfrm },
        { "wctob", (uintptr_t)&wctob },
        { "wctype", (uintptr_t)&wctype },
        { "wmemchr", (uintptr_t)&wmemchr },
        { "wmemcmp", (uintptr_t)&wmemcmp },
        { "wmemcpy", (uintptr_t)&wmemcpy },
        { "wmemmove", (uintptr_t)&wmemmove },
        { "wmemset", (uintptr_t)&wmemset },


        // libdl
        { "dlclose", (uintptr_t)&gangstar_dlclose },
        { "dlerror", (uintptr_t)&gangstar_dlerror },
        { "dlopen", (uintptr_t)&gangstar_dlopen },
        { "dlsym", (uintptr_t)&dlsym_soloader },


        // Errno
        { "__errno", (uintptr_t)&__errno_soloader },
        { "strerror", (uintptr_t)&strerror_soloader },
        { "strerror_r", (uintptr_t)&strerror_r_soloader },
        { "perror", (uintptr_t)&perror }, // TODO: errno translation


        // Strings
        { "memchr", (uintptr_t)&memchr },
        { "memrchr", (uintptr_t)&memrchr },
        { "strcasecmp", (uintptr_t)&strcasecmp },
        { "strcat", (uintptr_t)&strcat },
        { "strchr", (uintptr_t)&strchr },
        { "strcmp", (uintptr_t)&strcmp },
        { "strcoll", (uintptr_t)&strcoll },
        { "strcpy", (uintptr_t)&strcpy },
        { "strcspn", (uintptr_t)&strcspn },
        { "strdup", (uintptr_t)&strdup },
        { "strlcat", (uintptr_t)&strlcat },
        { "strlcpy", (uintptr_t)&strlcpy },
        { "strlen", (uintptr_t)&strlen },
        { "strncasecmp", (uintptr_t)&strncasecmp },
        { "strncat", (uintptr_t)&strncat },
        { "strncmp", (uintptr_t)&strncmp },
        { "strncpy", (uintptr_t)&strncpy },
        { "strnlen", (uintptr_t)&strnlen },
        { "strpbrk", (uintptr_t)&strpbrk },
        { "strrchr", (uintptr_t)&strrchr },
        { "strspn", (uintptr_t)&strspn },
        { "strstr", (uintptr_t)&strstr },
        { "strtok", (uintptr_t)&strtok },
        { "strtok_r", (uintptr_t)&strtok_r },
        { "strxfrm", (uintptr_t)&strxfrm },


        // Syscalls
        { "fork", (uintptr_t)&fork },
        { "getpagesize", (uintptr_t)&getpagesize },
        { "getpid", (uintptr_t)&getpid },
        { "sbrk", (uintptr_t)&sbrk },
        { "syscall", (uintptr_t)&syscall },
        { "sysconf", (uintptr_t)&ret0 },
        { "system", (uintptr_t)&system },
        { "waitpid", (uintptr_t)&ret0 },


        // Time
        { "clock", (uintptr_t)&clock_soloader },
        { "clock_getres", (uintptr_t)&clock_getres_soloader },
        { "clock_gettime", (uintptr_t)&clock_gettime_soloader },
        { "difftime", (uintptr_t)&difftime },
        { "gettimeofday", (uintptr_t)&gettimeofday },
        { "getuid", (uintptr_t)&gangstar_get_uid },
        { "geteuid", (uintptr_t)&gangstar_get_euid },
        { "getgid", (uintptr_t)&gangstar_get_gid },
        { "getegid", (uintptr_t)&gangstar_get_egid },
        { "getpwuid", (uintptr_t)&gangstar_getpwuid },
        { "pread", (uintptr_t)&pread_soloader },
        { "openlog", (uintptr_t)&gangstar_openlog },
        { "closelog", (uintptr_t)&gangstar_closelog },
        { "syslog", (uintptr_t)&gangstar_syslog },
        { "gmtime", (uintptr_t)&gmtime },
        { "gmtime64", (uintptr_t)&gmtime64 },
        { "gmtime_r", (uintptr_t)&gmtime_r },
        { "localtime", (uintptr_t)&localtime },
        { "localtime64", (uintptr_t)&localtime64 },
        { "localtime_r", (uintptr_t)&localtime_r },
        { "mktime", (uintptr_t)&mktime },
        { "mktime64", (uintptr_t)&mktime64 },
        { "nanosleep", (uintptr_t)&gangstar_nanosleep },
        { "strftime", (uintptr_t)&strftime },
        { "time", (uintptr_t)&time },
        { "tzset", (uintptr_t)&tzset },
        { "daylight", (uintptr_t)&_daylight },
        { "tzname", (uintptr_t)_tzname },


        // Temp
        { "mkstemp", (uintptr_t)&mkstemp },
        { "mktemp", (uintptr_t)&mktemp },
        { "tmpfile", (uintptr_t)&tmpfile },
        { "tmpnam", (uintptr_t)&tmpnam },


        // stdlib
        { "abort", (uintptr_t)&abort_soloader },
        { "atof", (uintptr_t)&atof },
        { "atoi", (uintptr_t)&atoi },
        { "atol", (uintptr_t)&atol },
        { "atoll", (uintptr_t)&atoll },
        { "bsearch", (uintptr_t)&bsearch },
        { "exit", (uintptr_t)&exit_soloader },
        { "lrand48", (uintptr_t)&lrand48 },
        { "prctl", (uintptr_t)&ret0 },
        { "sleep", (uintptr_t)&gangstar_sleep },
        { "srand48", (uintptr_t)&srand48 },
        { "strtod", (uintptr_t)&strtod },
        { "strtof", (uintptr_t)&strtof },
        { "strtoimax", (uintptr_t)&strtoimax },
        { "strtol", (uintptr_t)&strtol },
        { "strtold", (uintptr_t)&strtold },
        { "strtoll", (uintptr_t)&strtoll },
        { "strtoul", (uintptr_t)&strtoul },
        { "strtoull", (uintptr_t)&strtoull },
        { "strtoumax", (uintptr_t)&strtoumax },
        { "usleep", (uintptr_t)&gangstar_usleep },

        #ifdef USE_SCELIBC_IO
            { "qsort", (uintptr_t)&sceLibcBridge_qsort },
            { "rand", (uintptr_t)&sceLibcBridge_rand },
            { "srand", (uintptr_t)&sceLibcBridge_srand },
        #else
            { "qsort", (uintptr_t)&qsort },
            { "rand", (uintptr_t)&rand },
            { "srand", (uintptr_t)&srand },
        #endif


        // Env
        { "getenv", (uintptr_t)&getenv_soloader },
        { "setenv", (uintptr_t)&setenv_soloader },


        // Jmp
        { "setjmp", (uintptr_t)&setjmp }, // TODO: May have different struct size?
        { "longjmp", (uintptr_t)&longjmp }, // TODO: May have different struct size?


        // Signals
        { "bsd_signal", (uintptr_t)&signal },
        { "raise", (uintptr_t)&raise },
        { "sigaction", (uintptr_t)&sigaction },


        // Locale
        { "freelocale", (uintptr_t)&freelocale },
        { "localeconv", (uintptr_t)&localeconv },
        { "newlocale", (uintptr_t)&newlocale },
        { "setlocale", (uintptr_t)&setlocale },
        { "uselocale", (uintptr_t)&uselocale },


        // zlib
        { "adler32", (uintptr_t)&adler32 },
        { "compress", (uintptr_t)&compress },
        { "compressBound", (uintptr_t)&compressBound },
        { "crc32", (uintptr_t)&crc32 },
        { "zlibVersion", (uintptr_t)&zlibVersion },
        { "zError", (uintptr_t)&zError },
        { "deflate", (uintptr_t)&deflate },
        { "deflateEnd", (uintptr_t)&deflateEnd },
        { "deflateInit2_", (uintptr_t)&deflateInit2_ },
        { "deflateInit_", (uintptr_t)&deflateInit_ },
        { "deflateReset", (uintptr_t)&deflateReset },
        { "gzclose", (uintptr_t)&gzclose },
        { "gzgets", (uintptr_t)&gzgets },
        { "gzopen", (uintptr_t)&gzopen },
        { "inflate", (uintptr_t)&gangstar_inflate },
        { "inflateEnd", (uintptr_t)&inflateEnd },
        { "inflateInit2_", (uintptr_t)&inflateInit2_ },
        { "inflateInit_", (uintptr_t)&inflateInit_ },
        { "inflateReset", (uintptr_t)&inflateReset },
        { "inflateReset2", (uintptr_t)&inflateReset2 },
        { "uncompress", (uintptr_t)&gangstar_uncompress },
};

void *gangstar_builtin_symbol(const char *symbol) {
    if (!symbol) return NULL;
    for (int i = 0; i < sizeof(default_dynlib) / sizeof(default_dynlib[0]); i++) {
        if (strcmp(symbol, default_dynlib[i].symbol) == 0) {
            // dlsym returns the target address, not the address of our table slot.
            return (void *)default_dynlib[i].func;
        }
    }

    void *gl_function = vglGetProcAddress(symbol);
    if (gl_function) return gl_function;
    return NULL;
}

void *dlsym_soloader(void *handle, const char *symbol) {
    return gangstar_dlsym(handle, symbol);
}

void resolve_imports(so_module* mod) {
    __sF_fake[0] = *stdin;
    __sF_fake[1] = *stdout;
    __sF_fake[2] = *stderr;

    int missing = 0;
    uint32_t imports = 0;
    const char *first_missing = NULL;
    l_info("Gangstar resolver: scanning %u dynamic symbols", mod->num_dynsym);
    for (uint32_t i = 0; i < mod->num_dynsym; ++i) {
        Elf32_Sym *sym = &mod->dynsym[i];
        if (sym->st_shndx != SHN_UNDEF || !sym->st_name || ELF32_ST_BIND(sym->st_info) == STB_WEAK)
            continue;
        ++imports;
        const char *name = mod->dynstr + sym->st_name;
        if (!dlsym_soloader(NULL, name)) {
            if (!first_missing) first_missing = name;
            ++missing;
        }
    }
    l_info("Gangstar resolver: checked %u required imports; unresolved=%d", imports, missing);
    if (missing) fatal_error("Gangstar: %d required imports unresolved; first: %s. See port.log.",
                             missing, first_missing);
    l_info("Gangstar resolver: applying import relocations");
    so_resolve(mod, default_dynlib, sizeof(default_dynlib), 0);
    l_success("Gangstar resolver: import relocations applied");
}
