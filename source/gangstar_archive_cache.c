/* Immutable archive blocks shared across independent descriptor lifetimes. */
#include "gangstar_archive_cache.h"
#include <string.h>
#include <errno.h>
#include <limits.h>

static int protected_offset(const RioArchiveCache *cache, int archive, uint64_t offset) {
    if (!cache->protect_limit || archive != cache->protect_archive) return 0;
    if (offset + RIO_CACHE_BLOCK_SIZE > cache->protect_begin && offset < cache->protect_end) return 1;
    for (unsigned i = 0; i < cache->protect_extra_count; ++i)
        if (offset + RIO_CACHE_BLOCK_SIZE > cache->protect_extra[i][0] && offset < cache->protect_extra[i][1]) return 1;
    return 0;
}
int rio_archive_cache_protect_extra(RioArchiveCache *cache, uint64_t begin, uint64_t end) {
    pthread_mutex_lock(&cache->lock);
    int ok = end > begin && cache->protect_extra_count < RIO_CACHE_PROTECT_EXTRA;
    if (ok) {
        cache->protect_extra[cache->protect_extra_count][0] = begin;
        cache->protect_extra[cache->protect_extra_count][1] = end;
        ++cache->protect_extra_count;
    }
    pthread_mutex_unlock(&cache->lock);
    return ok;
}
void rio_archive_cache_protect(RioArchiveCache *cache, int archive, uint64_t begin, uint64_t end, unsigned limit) {
    pthread_mutex_lock(&cache->lock);
    if (limit >= cache->block_count) limit = cache->block_count / 2;   // never the whole cache
    cache->protect_archive = archive; cache->protect_begin = begin; cache->protect_end = end;
    cache->protect_limit = end > begin ? limit : 0;
    pthread_mutex_unlock(&cache->lock);
}
static void note_protect_fill(RioArchiveCache *cache, uint64_t block_start) {
    // Only the main range is reported (the extra ranges are listed in the source).
    if (block_start + RIO_CACHE_BLOCK_SIZE <= cache->protect_begin || block_start >= cache->protect_end) return;
    uint64_t index = (block_start - cache->protect_begin / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE) / RIO_CACHE_BLOCK_SIZE;
    if (index < RIO_CACHE_PROTECT_SEEN_BYTES * 8u) cache->protect_seen[index >> 3] |= (unsigned char)(1u << (index & 7));
}
unsigned rio_archive_cache_protect_new_fills(RioArchiveCache *cache, uint64_t *offsets, unsigned max) {
    unsigned n = 0;
    pthread_mutex_lock(&cache->lock);
    uint64_t base = cache->protect_begin / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE;
    for (unsigned i = 0; i < RIO_CACHE_PROTECT_SEEN_BYTES * 8u && n < max; ++i) {
        unsigned char bit = (unsigned char)(1u << (i & 7));
        if ((cache->protect_seen[i >> 3] & bit) && !(cache->protect_reported[i >> 3] & bit)) {
            cache->protect_reported[i >> 3] |= bit;
            offsets[n++] = base + (uint64_t)i * RIO_CACHE_BLOCK_SIZE;
        }
    }
    pthread_mutex_unlock(&cache->lock);
    return n;
}
int rio_archive_cache_init(RioArchiveCache *cache, void *memory) {
    return rio_archive_cache_init_blocks(cache,memory,RIO_CACHE_BLOCKS);
}
int rio_archive_cache_init_blocks(RioArchiveCache *cache, void *memory, unsigned blocks) {
    if(!memory || !blocks || blocks>RIO_CACHE_BLOCKS)return EINVAL;
    memset(cache, 0, sizeof(*cache));
    int result = pthread_mutex_init(&cache->lock, NULL);
    if (result) return result;
    result = pthread_cond_init(&cache->changed, NULL);
    if (result) pthread_mutex_destroy(&cache->lock);
    else { cache->memory = memory;cache->block_count=blocks; }
    return result;
}

// Every block of the range is in the cache (read ahead by a loading thread).
static int all_cached(RioArchiveCache *cache, int archive, uint64_t offset, size_t count) {
    const uint64_t first = offset / RIO_CACHE_BLOCK_SIZE, last = (offset + count - 1) / RIO_CACHE_BLOCK_SIZE;
    uint64_t present = 0;
    if (last - first >= cache->block_count) return 0;
    pthread_mutex_lock(&cache->lock);
    for (unsigned i = 0; i < cache->block_count; ++i) {
        const RioArchiveBlock *b = &cache->blocks[i];
        const uint64_t at = b->offset / RIO_CACHE_BLOCK_SIZE;
        present += b->valid && !b->loading && b->archive == archive && at >= first && at <= last;
    }
    pthread_mutex_unlock(&cache->lock);
    return present == last - first + 1;
}

ssize_t rio_archive_cache_read(RioArchiveCache *cache, int archive, uint64_t file_size,
    void *destination, size_t count, uint64_t offset, RioArchiveReadAt read_at, void *context) {
    if (count > SIZE_MAX / 2) { errno = EINVAL; return -1; }
    if (count && !destination) { errno = EFAULT; return -1; }
    if (!count || offset >= file_size) return 0;
    if ((uint64_t)count > file_size - offset) count = (size_t)(file_size - offset);
    size_t done = 0;
    // Large single requests (whole DDS lightmaps, world chunks: 0.5-16 MiB)
    // are read once and never reused from this cache. Routing them through it
    // cost an extra memcpy per byte, a metadata scan per 32 KiB, and evicted
    // the small hot index/metadata blocks for everyone else. The archives are
    // immutable, so read the block-aligned middle directly into the caller's
    // buffer. Each physical read stays at the existing 256 KiB batch size so
    // audio streaming still interleaves between them.
    const int direct = count >= RIO_CACHE_DIRECT_MIN && !all_cached(cache, archive, offset, count);
    while (done < count) {
        uint64_t block_offset = offset / RIO_CACHE_BLOCK_SIZE * RIO_CACHE_BLOCK_SIZE;
        size_t within = (size_t)(offset - block_offset);
        if (direct && !within && count - done >= RIO_CACHE_BLOCK_SIZE) {
            size_t take = count - done;
            if (take > RIO_CACHE_DIRECT_CHUNK) take = RIO_CACHE_DIRECT_CHUNK;
            take -= take % RIO_CACHE_BLOCK_SIZE;
            size_t loaded = 0;
            while (loaded < take) {
                ssize_t n = read_at(context, (unsigned char *)destination + done + loaded,
                    take - loaded, offset + loaded);
                if (n < 0) { if (errno == EINTR) continue; return done ? (ssize_t)done : -1; }
                if (!n) break;
                if ((size_t)n > take - loaded) { errno = EIO; return done ? (ssize_t)done : -1; }
                loaded += (size_t)n;
            }
            pthread_mutex_lock(&cache->lock);
            cache->stats.disk_bytes += loaded; cache->stats.miss_bytes += loaded;
            cache->stats.direct_bytes += loaded;
            pthread_mutex_unlock(&cache->lock);
            done += loaded; offset += loaded;
            if (loaded != take) { if (!done) errno = EIO; return done ? (ssize_t)done : -1; }
            continue;
        }
        size_t take = RIO_CACHE_BLOCK_SIZE - within;
        if (take > count - done) take = count - done;
        // Metadata/copy lock never covers disk I/O. Loading blocks are pinned;
        // matching requests wait for that fill, independent requests proceed.
        pthread_mutex_lock(&cache->lock);
retry: ;
        unsigned victim = cache->block_count, unprotected = cache->block_count, held = 0;
        int found = 0;
        for (unsigned i = 0; i < cache->block_count; ++i) {
            RioArchiveBlock *b = &cache->blocks[i];
            if (b->loading) {
                if (b->archive == archive && b->offset == block_offset) {
                    pthread_cond_wait(&cache->changed, &cache->lock);
                    goto retry;
                }
                continue;
            }
            if (b->valid && b->archive == archive && b->offset == block_offset) {
                victim = i; found = 1; break;
            }
            held += b->valid && b->protect;
            if (victim == cache->block_count || !b->valid ||
                (cache->blocks[victim].valid && b->age < cache->blocks[victim].age))
                victim = i;
            if (!(b->valid && b->protect) && (unprotected == cache->block_count || !b->valid ||
                (cache->blocks[unprotected].valid && b->age < cache->blocks[unprotected].age)))
                unprotected = i;
        }
        // Keep protected blocks while within the limit and anything else can go.
        if (!found && held <= cache->protect_limit && unprotected != cache->block_count) victim = unprotected;
        if (victim == cache->block_count) {
            pthread_cond_wait(&cache->changed, &cache->lock);
            goto retry;
        }
        RioArchiveBlock *block = &cache->blocks[victim];
        if (!found) {
            // Batch cold sequential fills into at most 256 KiB. Reserve a
            // contiguous cache span before releasing the metadata lock, so
            // all destinations remain pinned while the single disk read runs.
            unsigned batch=(unsigned)((count-done+within+RIO_CACHE_BLOCK_SIZE-1)/RIO_CACHE_BLOCK_SIZE);
            unsigned maximum=(256u*1024u)/RIO_CACHE_BLOCK_SIZE;
            // A small read straddling a block boundary fetches both blocks in
            // one request: each physical read costs ~8-20 ms of latency on the
            // memory card, far more than the extra 32 KiB of transfer.
            if(direct)batch=1; // direct: unaligned head/tail only
            if(batch>maximum)batch=maximum;
            if(batch>cache->block_count)batch=cache->block_count;
            if(batch<2)batch=1;
            unsigned span=victim;
            if(span+batch>cache->block_count)span=cache->block_count-batch;
            for(unsigned j=0;j<batch;++j)if(cache->blocks[span+j].loading) {batch=1;span=victim;break;}
            victim=span;block=&cache->blocks[victim];
            for(unsigned j=1;j<batch;++j) {
                if(cache->blocks[victim+j].loading) {batch=j;break;}
                if(cache->blocks[victim+j].valid && cache->blocks[victim+j].protect) {batch=j;break;}
                int present=0;
                for(unsigned k=0;k<cache->block_count;++k) {
                    RioArchiveBlock *b=&cache->blocks[k];
                    if((b->valid || b->loading) && b->archive==archive &&
                       b->offset==block_offset+(uint64_t)j*RIO_CACHE_BLOCK_SIZE) {present=1;break;}
                }
                if(present) {batch=j;break;}
            }
            for(unsigned j=0;j<batch;++j)
                cache->blocks[victim+j]=(RioArchiveBlock){.archive=archive,
                    .offset=block_offset+(uint64_t)j*RIO_CACHE_BLOCK_SIZE,.loading=1};
            pthread_mutex_unlock(&cache->lock);
            size_t needed = (size_t)batch*RIO_CACHE_BLOCK_SIZE;
            if (file_size - block_offset < needed) needed = (size_t)(file_size - block_offset);
            size_t loaded = 0;
            int error = 0;
            while (loaded < needed) {
                ssize_t n = read_at(context, cache->memory + victim * RIO_CACHE_BLOCK_SIZE + loaded,
                    needed - loaded, block_offset + loaded);
                if (n < 0) { if (errno == EINTR) continue; error = 1; break; }
                if (!n) break;
                if ((size_t)n > needed - loaded) { errno = EIO; error = 1; break; }
                loaded += (size_t)n;
            }
            pthread_mutex_lock(&cache->lock);
            cache->stats.disk_bytes += loaded;
            if (error || loaded != needed) {
                if (!error) errno = EIO; // archive changed/truncated; do not cache it
                for(unsigned j=0;j<batch;++j)cache->blocks[victim+j].loading=0;
                pthread_cond_broadcast(&cache->changed);
                pthread_mutex_unlock(&cache->lock);
                return done ? (ssize_t)done : -1;
            }
            for(unsigned j=0;j<batch;++j) {
                size_t length=loaded-(size_t)j*RIO_CACHE_BLOCK_SIZE;
                if(length>RIO_CACHE_BLOCK_SIZE)length=RIO_CACHE_BLOCK_SIZE;
                uint64_t block_start=block_offset+(uint64_t)j*RIO_CACHE_BLOCK_SIZE;
                cache->blocks[victim+j]=(RioArchiveBlock){.archive=archive,
                    .offset=block_start,.length=length,.valid=1,.age=++cache->age,
                    .protect=protected_offset(cache,archive,block_start)};
                if (cache->blocks[victim+j].protect) note_protect_fill(cache, block_start);
            }
            cache->stats.fills+=batch;
            cache->stats.miss_bytes += take;
            if (protected_offset(cache, archive, block_offset)) cache->stats.protected_miss_bytes += take;
            pthread_cond_broadcast(&cache->changed);
        } else {
            cache->stats.hit_bytes += take;
            if (block->protect) cache->stats.protected_hit_bytes += take;
        }
        memcpy((unsigned char *)destination + done,
            cache->memory + victim * RIO_CACHE_BLOCK_SIZE + within, take);
        block->age = ++cache->age;
        pthread_mutex_unlock(&cache->lock);
        done += take; offset += take;
    }
    return (ssize_t)done;
}

RioArchiveStats rio_archive_cache_stats(RioArchiveCache *cache) {
    pthread_mutex_lock(&cache->lock);
    RioArchiveStats stats = cache->stats;
    cache->stats = (RioArchiveStats){0};
    for (unsigned i = 0; i < cache->block_count; ++i)
        stats.protected_blocks += cache->blocks[i].valid && cache->blocks[i].protect;
    pthread_mutex_unlock(&cache->lock);
    return stats;
}
