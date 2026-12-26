#include "gangstar_texture_lod.h"
#include "gangstar_archive_cache.h"
#include "gangstar_source_cache.h"
#include "gangstar_heap_usage.h"
#include "gangstar_memory_relief.h"
#include "utils/logger.h"
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#if defined(__vita__)
#include <malloc.h>
#include <psp2/kernel/threadmgr.h>
#endif
#ifdef GANGSTAR_SMALL_LIGHTMAPS
// Each generated buffer is transferred to the native memory file. Its native
// reference-counted destructor frees the buffer when the reader is released.
extern void gangstar_host_heap_allocated(void *,size_t,uintptr_t) __attribute__((weak));
static atomic_uint made, rejected, source_hits, source_misses, original_streamed;
static int source_preloading;
static _Atomic uint64_t source_hit_bytes;
static RioSourceCache source_cache;
static pthread_mutex_t source_lock=PTHREAD_MUTEX_INITIALIZER;
static size_t source_budget(size_t reader_bytes) {
    size_t limit=RIO_SOURCE_CACHE_LIMIT;
#ifdef __vita__
    limit=rio_source_allowance(limit,source_cache.bytes,gangstar_heap_used_recent(),192u*1024u*1024u,reader_bytes);
#else
    (void)reader_bytes;
#endif
    rio_source_trim(&source_cache,limit);return limit;
}
static _Atomic uint64_t saved, original_hit_bytes;
static atomic_uint original_hits;
// Worker and game reads must not share a per-descriptor cursor lock.
static int source_fds[2][2]={{-1,-1},{-1,-1}};
static const char *paths[] = {
    "ux0:/data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb",
    "ux0:/data/gangstarrio/patch.12136.com.gameloft.android.ANMP.GloftG4HM.obb"
};
static const uint64_t lengths[] = {UINT64_C(2119380688), UINT64_C(3709754)};
static int read_exact(int fd, void *data, size_t length, uint64_t offset,int background) {
    size_t done = 0;
    while (done < length) {
#ifdef __vita__
        // Outside any cache/descriptor lock: foreground/audio reads take priority.
        while(background && gangstar_archive_demand_busy())sceKernelDelayThread(1000);
#endif
        size_t take=length-done;
        size_t chunk=background==2?16u*1024u:64u*1024u;
        if(background && take>chunk)take=chunk;
        ssize_t n = gangstar_archive_pread(fd, (char *)data + done, take, offset + done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        done += n;
#ifdef __vita__
        if(background && done<length)sceKernelDelayThread(1000);
#endif
    }
    return 1;
}
#endif
#ifdef GANGSTAR_SMALL_LIGHTMAPS
/* Reduced car textures (rio_lod_car_name) stay out of the shared source cache
 * so they never displace its fixed preload, but every car spawn re-read them
 * on the frame thread (100-124 ms each, hardware 1 Dec 2026). Keep the few
 * of them in a small cache of their own. Callers hold source_lock. */
#define RIO_CAR_CACHE_SLOTS 8u
static struct { int archive; uint64_t offset; uint32_t size, length; void *data; uint64_t age; } car_cache[RIO_CAR_CACHE_SLOTS];
static uint64_t car_age;
static unsigned car_hits, car_stores;
static void *car_cache_clone(int archive, uint64_t offset, uint32_t size, uint32_t *length) {
    for (unsigned i = 0; i < RIO_CAR_CACHE_SLOTS; ++i)
        if (car_cache[i].data && car_cache[i].archive == archive && car_cache[i].offset == offset && car_cache[i].size == size) {
            void *copy = malloc(car_cache[i].length);
            if (!copy) return NULL;
            memcpy(copy, car_cache[i].data, car_cache[i].length);
            car_cache[i].age = ++car_age; ++car_hits;
            *length = car_cache[i].length;
            return copy;
        }
    return NULL;
}
static void car_cache_store(int archive, uint64_t offset, uint32_t size, const void *data, uint32_t length) {
#ifdef __vita__
    if (gangstar_heap_used_recent() + length > 192u * 1024u * 1024u) return;   // same watermark as the source cache
#endif
    unsigned slot = 0;
    for (unsigned i = 0; i < RIO_CAR_CACHE_SLOTS; ++i) {
        if (car_cache[i].data && car_cache[i].archive == archive && car_cache[i].offset == offset && car_cache[i].size == size) return;
        if (!car_cache[i].data) { slot = i; break; }
        if (car_cache[i].age < car_cache[slot].age) slot = i;
    }
    void *copy = malloc(length);
    if (!copy) return;
    memcpy(copy, data, length);
    free(car_cache[slot].data);
    car_cache[slot].archive = archive; car_cache[slot].offset = offset; car_cache[slot].size = size;
    car_cache[slot].length = length; car_cache[slot].data = copy; car_cache[slot].age = ++car_age; ++car_stores;
}
static size_t car_cache_clear(void) {
    size_t freed = 0;
    for (unsigned i = 0; i < RIO_CAR_CACHE_SLOTS; ++i)
        if (car_cache[i].data) { freed += car_cache[i].length; free(car_cache[i].data); car_cache[i].data = NULL; }
    return freed;
}
#endif
static const void *texture_source_get(int archive, uint64_t offset, uint32_t size,
    const char *name, uint32_t *output_size, int original, int background) {
#ifdef GANGSTAR_SMALL_LIGHTMAPS
    if (!output_size || (original && (archive!=0 || !rio_lod_original_source(name))) ||
        archive < 0 || archive > 1 || !rio_lod_name(name) || (size != 2796344 && size != 699192 && size != 349672) ||
        offset >= lengths[archive] || size > lengths[archive] - offset) return NULL;
    // These owned startup readers do not populate or trim the fixed source cache.
    int transient_car=!original && rio_lod_car_name(name);
    pthread_mutex_lock(&source_lock);
    size_t cache_limit=transient_car?0:source_budget(size), cached_size=0;
    RioSourceKey key={archive,original,offset,size};
    if(background && rio_source_find(&source_cache,key)) {pthread_mutex_unlock(&source_lock);return NULL;}
    void *cached=NULL;
    if(transient_car) {
        uint32_t car_length=0;
        cached=car_cache_clone(archive,offset,size,&car_length);
        cached_size=car_length;
    } else cached=rio_source_clone(&source_cache,key,&cached_size);
    if(cached) {
        ++source_hits;source_hit_bytes+=cached_size;++made;saved+=size-cached_size;
        if(original){++original_hits;original_hit_bytes+=size;}
        if(!background && gangstar_host_heap_allocated)gangstar_host_heap_allocated(cached,cached_size,(uintptr_t)0xfffffff0u);
        *output_size=(uint32_t)cached_size;pthread_mutex_unlock(&source_lock);return cached;
    }
    if(!transient_car && rio_source_find(&source_cache,key)) {rio_source_trim(&source_cache,0);cache_limit=0;}
    ++source_misses;
    // A native miss reads the whole lightmap anyway. Rotate older demand
    // lightmaps within the spare space; never displace the fixed preload.
    int spare_fill=original && !source_preloading;
    if(spare_fill && !rio_source_lightmap_room(&source_cache,size,cache_limit)) {
        ++original_streamed;pthread_mutex_unlock(&source_lock);return NULL;
    }
    int *fds=source_fds[background!=0];
    if (fds[archive] < 0) {
        int fd = open(paths[archive], O_RDONLY); struct stat st;
        if (fd < 0) { ++rejected; pthread_mutex_unlock(&source_lock);return NULL; }
        if (fstat(fd, &st) || (uint64_t)st.st_size != lengths[archive]) {
            close(fd); ++rejected;pthread_mutex_unlock(&source_lock);return NULL;
        }
        gangstar_archive_track(fd, paths[archive], O_RDONLY);
        fds[archive] = fd;
    }
    pthread_mutex_unlock(&source_lock);
    unsigned char header[128]; RioTextureLod plan;
    if (!read_exact(fds[archive], header, sizeof(header), offset,background) || !rio_lod_plan_named(header, size, &plan,name)) {
        ++rejected; return NULL;
    }
    if (original) {
        // Validate the original DDS first, then retain every byte unchanged.
        plan.skip=0;plan.output_size=size;memcpy(plan.header,header,128);
    }
    if (!plan.output_size || plan.output_size > size) { ++rejected; return NULL; }
    void *data = malloc(plan.output_size);
    if(!data && !transient_car) {
        pthread_mutex_lock(&source_lock);rio_source_trim(&source_cache,0);pthread_mutex_unlock(&source_lock);
        cache_limit=0;data=malloc(plan.output_size);
    }
    if (!data) { ++rejected; return NULL; }
    memcpy(data, plan.header, 128);
    if (!read_exact(fds[archive], (char *)data + 128, plan.output_size - 128, offset + 128 + plan.skip,background)) {
        free(data); ++rejected; return NULL;
    }
    if (transient_car) {
        pthread_mutex_lock(&source_lock);car_cache_store(archive,offset,size,data,plan.output_size);pthread_mutex_unlock(&source_lock);
    }
    if (!transient_car) {
    pthread_mutex_lock(&source_lock);
    cache_limit=source_budget(0);
    size_t available=cache_limit>source_cache.bytes?cache_limit-source_cache.bytes:0;
    for(unsigned i=0;i<RIO_SOURCE_CACHE_SLOTS;++i)
        if(source_cache.entries[i].data)available+=source_cache.entries[i].size;
    if(spare_fill)available=rio_source_lightmap_room(&source_cache,plan.output_size,cache_limit)?plan.output_size:0;
    if(available>=plan.output_size && (!spare_fill || source_cache.count<RIO_SOURCE_CACHE_SLOTS))rio_source_store(&source_cache,key,data,plan.output_size,cache_limit);
    RioSourceEntry *retained=rio_source_find(&source_cache,key);
    if(retained)retained->fixed=rio_lod_preload_source(name);
    pthread_mutex_unlock(&source_lock);
    }
    // Native destruction calls the imported free, which removes this entry.
    if (!background && gangstar_host_heap_allocated)
        gangstar_host_heap_allocated(data,plan.output_size,(uintptr_t)0xfffffff0u);
    ++made; saved += plan.skip;
    if (original && !background) { ++original_hits; original_hit_bytes += size; }
    l_info("RIO_LOD_CREATE name=%s original=%d source_bytes=%u reduced_bytes=%u width=%u height=%u", name, original, size, plan.output_size, rio_lod_u32(plan.header+16), rio_lod_u32(plan.header+12));
#ifdef GANGSTAR_RELEASE_PERF_LOG
    if (rio_lod_pedestrian_name(name))
        l_warn("RIO_PED_TEXTURE_LOD source_edge=2048 edge=%u source_bytes=%u reduced_bytes=%u",
            rio_lod_u32(plan.header+16),size,plan.output_size);
#endif
    *output_size = plan.output_size;
    return data;
#else
    (void)archive; (void)offset; (void)size; (void)name; (void)output_size; (void)original; (void)background;return NULL;
#endif
}
// Immutable main-OBB ranges only; independent positional reads preserve reader cursors.
int gangstar_lightmap_read_range(uint32_t offset,void *data,uint32_t start,uint32_t count) {
#ifdef GANGSTAR_SMALL_LIGHTMAPS
 if(!data || start>2796344u || count>2796344u-start ||
    offset>=lengths[0] || 2796344u>lengths[0]-offset)return 0;
 pthread_mutex_lock(&source_lock);
 if(source_fds[0][0]<0) {
  int fd=open(paths[0],O_RDONLY);struct stat st;
  if(fd<0 || fstat(fd,&st) || (uint64_t)st.st_size!=lengths[0]) {
   if(fd>=0)close(fd);
   pthread_mutex_unlock(&source_lock);return 0;
  }
  gangstar_archive_track(fd,paths[0],O_RDONLY);source_fds[0][0]=fd;
 }
 int fd=source_fds[0][0];pthread_mutex_unlock(&source_lock);
 return read_exact(fd,data,count,(uint64_t)offset+start,0);
#else
 (void)offset;(void)data;(void)start;(void)count;return 0;
#endif
}
void gangstar_texture_source_preloading(int active) {
#ifdef GANGSTAR_SMALL_LIGHTMAPS
    pthread_mutex_lock(&source_lock);source_preloading=active!=0;pthread_mutex_unlock(&source_lock);
#else
    (void)active;
#endif
}
const void *gangstar_texture_lod_get(int archive,uint64_t offset,uint32_t size,
    const char *name,uint32_t *output_size) {
    return texture_source_get(archive,offset,size,name,output_size,0,0);
}
const void *gangstar_texture_original_get(int archive,uint64_t offset,uint32_t size,
    const char *name,uint32_t *output_size) {
    return texture_source_get(archive,offset,size,name,output_size,1,0);
}
#ifdef GANGSTAR_SMALL_LIGHTMAPS
size_t gangstar_texture_source_relieve(size_t bytes) {
    // Reached from allocation failures anywhere: never wait for the cache.
    if(pthread_mutex_trylock(&source_lock))return 0;
    size_t before=source_cache.bytes;
    rio_source_trim(&source_cache,before>bytes?before-bytes:0);
    size_t freed=before-source_cache.bytes;
    if(freed<bytes)freed+=car_cache_clear();
    pthread_mutex_unlock(&source_lock);return freed;
}
#endif
// A reduced (non-original) world texture already in the source cache: the
// synchronous path then only copies it, so streaming would gain nothing.
int gangstar_texture_lod_cached(uint32_t offset,uint32_t size) {
#ifdef GANGSTAR_SMALL_LIGHTMAPS
 RioSourceKey key={0,0,offset,size};
 pthread_mutex_lock(&source_lock);int found=rio_source_find(&source_cache,key)!=NULL;pthread_mutex_unlock(&source_lock);
 return found;
#else
 (void)offset;(void)size;return 0;
#endif
}
// Streaming worker: a plain copy of a cached original (lightmap) source, taken
// in chunks so the frame thread never waits on source_lock for a whole 2.8 MB
// copy. NULL when it is not cached (or left the cache midway).
void *gangstar_texture_original_clone(uint32_t offset,uint32_t size,size_t *length) {
#ifdef GANGSTAR_SMALL_LIGHTMAPS
 RioSourceKey key={0,1,offset,size};
 pthread_mutex_lock(&source_lock);
 RioSourceEntry *e=rio_source_find(&source_cache,key);size_t total=e?e->size:0;
 pthread_mutex_unlock(&source_lock);
 if(!total || !length)return NULL;
 unsigned char *copy=malloc(total);if(!copy)return NULL;
 for(size_t done=0;done<total;) {
  size_t take=total-done>256u*1024u?256u*1024u:total-done;
  pthread_mutex_lock(&source_lock);
  e=rio_source_find(&source_cache,key);
  if(!e || e->size!=total){pthread_mutex_unlock(&source_lock);free(copy);return NULL;}
  memcpy(copy+done,(const unsigned char *)e->data+done,take);
  pthread_mutex_unlock(&source_lock);
  done+=take;
 }
 *length=total;return copy;
#else
 (void)offset;(void)size;(void)length;return NULL;
#endif
}
int gangstar_texture_source_cached(uint32_t offset,uint32_t size) {
#ifdef GANGSTAR_SMALL_LIGHTMAPS
 RioSourceKey key={0,1,offset,size};
 pthread_mutex_lock(&source_lock);int found=rio_source_find(&source_cache,key)!=NULL;pthread_mutex_unlock(&source_lock);
 return found;
#else
 (void)offset;(void)size;return 0;
#endif
}
int gangstar_texture_source_prepare(uint32_t offset,uint32_t size,const char *name) {
 uint32_t length=0;void *data=(void *)texture_source_get(0,offset,size,name,&length,1,2);
 free(data);return gangstar_texture_source_cached(offset,size);
}
void gangstar_texture_lod_report(unsigned frame) {
    (void)frame;
#ifdef GANGSTAR_SMALL_LIGHTMAPS
    l_info("RIO_LOD frame=%u mode=owned_reader_buffers created=%u fallback=%u logical_reduction_bytes=%llu",
        frame, made, rejected, (unsigned long long)saved);
#if defined(__vita__) && defined(DEBUG_SOLOADER)
    if (made) {
        struct mallinfo heap = mallinfo();
        l_info("RIO_LOD_HEAP frame=%u arena=%d used=%d free=%d", frame, heap.arena, heap.uordblks, heap.fordblks);
    }
#endif
    if (original_hits) {
        l_info("RIO_LIGHTMAP_SOURCE hits=%u avoided_read_bytes=%llu",
            original_hits,(unsigned long long)original_hit_bytes);
    }
    l_info("RIO_LIGHTMAP_STREAM native_partial_read_fallbacks=%u",original_streamed);
    original_streamed=0;
    original_hits=0;original_hit_bytes=0;
    pthread_mutex_lock(&source_lock);
    {   unsigned entries=0;size_t bytes=0;
        for(unsigned i=0;i<RIO_CAR_CACHE_SLOTS;++i)if(car_cache[i].data){++entries;bytes+=car_cache[i].length;}
        l_info("RIO_CAR_CACHE hits=%u stores=%u entries=%u bytes=%u",car_hits,car_stores,entries,(unsigned)bytes);
        car_hits=car_stores=0; }
    l_info("RIO_SOURCE_CACHE hits=%u misses=%u avoided_read_bytes=%llu entries=%u bytes=%u limit=%u evictions=%u",
        source_hits,source_misses,(unsigned long long)source_hit_bytes,source_cache.count,
        (unsigned)source_cache.bytes,RIO_SOURCE_CACHE_LIMIT,source_cache.evictions);
    source_hits=source_misses=source_cache.evictions=0;source_hit_bytes=0;
    pthread_mutex_unlock(&source_lock);
    made = rejected = 0; saved = 0;
#else
    (void)frame;
#endif
}
