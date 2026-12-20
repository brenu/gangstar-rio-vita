#ifndef GANGSTAR_ARCHIVE_CACHE_H
#define GANGSTAR_ARCHIVE_CACHE_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <pthread.h>
#include <stdio.h>
#ifndef RIO_CACHE_BLOCK_KIB
#define RIO_CACHE_BLOCK_KIB 128
#endif
#if RIO_CACHE_BLOCK_KIB != 32 && RIO_CACHE_BLOCK_KIB != 64 && RIO_CACHE_BLOCK_KIB != 128
#error "Supported archive cache blocks are 32, 64 or 128 KiB"
#endif
#define RIO_CACHE_BLOCK_SIZE (RIO_CACHE_BLOCK_KIB * 1024)
#ifndef RIO_CACHE_MIB
#define RIO_CACHE_MIB 16
#endif
#if RIO_CACHE_MIB != 16 && RIO_CACHE_MIB != 32 && RIO_CACHE_MIB != 64
#error "Supported archive cache sizes are 16, 32 or 64 MiB"
#endif
#define RIO_CACHE_BLOCKS (RIO_CACHE_MIB * 1024 / RIO_CACHE_BLOCK_KIB)
// Requests at least this large bypass the block cache (see rio_archive_cache_read).
#ifndef RIO_CACHE_DIRECT_MIN
#define RIO_CACHE_DIRECT_MIN (512u * 1024u)
#endif
#define RIO_CACHE_DIRECT_CHUNK (256u * 1024u)
#ifndef RIO_CACHE_PROTECT_BLOCKS
#define RIO_CACHE_PROTECT_BLOCKS (RIO_CACHE_BLOCKS * 3 / 8)   // 6 MiB of the 16 MiB cache
#endif
#define RIO_CACHE_PROTECT_EXTRA 8
#define RIO_CACHE_PROTECT_SEEN_BYTES 256   // 2048 blocks: 64 MiB at 32 KiB blocks
typedef ssize_t (*RioArchiveReadAt)(void *, void *, size_t, uint64_t);
typedef struct {
    uint64_t offset, age;
    size_t length;
    int archive, valid, loading, protect;
} RioArchiveBlock;
typedef struct {
    uint64_t hit_bytes, miss_bytes, disk_bytes, fills, direct_bytes;
    uint64_t protected_hit_bytes, protected_miss_bytes;
    unsigned protected_blocks;   // currently held (not reset by stats reads)
} RioArchiveStats;
typedef struct {
    unsigned char *memory;
    unsigned block_count;
    RioArchiveBlock blocks[RIO_CACHE_BLOCKS];
    uint64_t age;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    RioArchiveStats stats;
    // Protected range: small hot reads (pedestrian animation blocks) that a
    // district load would otherwise evict. Up to protect_limit blocks are kept
    // until nothing unprotected is left to evict.
    int protect_archive;
    uint64_t protect_begin, protect_end;
    unsigned protect_limit;
    // Protected blocks filled from storage (bit per block from protect_begin),
    // so diagnostic runs can list the animation blocks to warm ahead of time.
    unsigned char protect_seen[RIO_CACHE_PROTECT_SEEN_BYTES], protect_reported[RIO_CACHE_PROTECT_SEEN_BYTES];
    // Further protected ranges in the same archive (single entries loaded on
    // the frame thread, e.g. script-spawned vehicle models), within the same limit.
    uint64_t protect_extra[RIO_CACHE_PROTECT_EXTRA][2];
    unsigned protect_extra_count;
} RioArchiveCache;
int rio_archive_cache_init(RioArchiveCache *, void *memory);
int rio_archive_cache_init_blocks(RioArchiveCache *, void *memory, unsigned blocks);
ssize_t rio_archive_cache_read(RioArchiveCache *, int archive, uint64_t file_size,
    void *destination, size_t count, uint64_t offset, RioArchiveReadAt, void *context);
RioArchiveStats rio_archive_cache_stats(RioArchiveCache *);
void rio_archive_cache_protect(RioArchiveCache *, int archive, uint64_t begin, uint64_t end, unsigned limit_blocks);
// One more protected range (after rio_archive_cache_protect); 0 when the list is full.
int rio_archive_cache_protect_extra(RioArchiveCache *, uint64_t begin, uint64_t end);
// Protected blocks filled from storage since the previous call (archive offsets).
unsigned rio_archive_cache_protect_new_fills(RioArchiveCache *, uint64_t *offsets, unsigned max);

void gangstar_archive_init(void);
int gangstar_archive_demand_busy(void);
int gangstar_archive_open_shared(const char *path); // -2: use ordinary open
void gangstar_archive_track(int fd, const char *path, int flags);
struct stat;
int gangstar_archive_stat(const char *path, struct stat *out); // -2: use ordinary stat
// Diagnostic: per-stage microseconds of one OBB fopen (shared, fdopen, stream, buffer, other).
void gangstar_archive_note_open(const uint64_t stage_us[5]);
void gangstar_archive_open_report(void);
void gangstar_archive_warm_protected(const uint32_t *kib, unsigned count);
// Protects main-OBB entries ({offset, size}) in the archive cache and loads them now.
void gangstar_archive_warm_entries(const uint32_t (*entries)[2], unsigned count);
ssize_t gangstar_archive_read(int fd, void *buffer, size_t size);
ssize_t gangstar_archive_pread(int fd, void *buffer, size_t size, off_t offset);
off_t gangstar_archive_seek(int fd, off_t offset, int whence);
int gangstar_archive_close(int fd);
void gangstar_archive_forget(int fd);
int gangstar_archive_expose(int fd);
FILE *gangstar_archive_stream(FILE *original, const char *path, const char *mode);
int gangstar_archive_fileno(FILE *stream);
FILE *gangstar_archive_fdopen(int fd, const char *mode);
// Closed shared OBB streams kept for reuse (see gangstar_archive_io.c).
FILE *gangstar_archive_pool_take(const char *path);   // NULL: open normally
int gangstar_archive_pool_put(FILE *stream);          // 1: kept (do not fclose)
void gangstar_archive_report(void);
void gangstar_archive_frame(unsigned frame);
typedef struct {
    uint64_t requested, returned, elapsed_us, disk_bytes, disk_us;
    unsigned calls, disk_calls;
} GangstarArchiveFrame;
GangstarArchiveFrame gangstar_archive_frame_stats(void);
#endif
