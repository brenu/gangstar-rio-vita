#include "gangstar_glq.h"
#ifdef GANGSTAR_ATLAS_STREAMING
#include <stdint.h>
void gangstar_atlas_stream_uploaded(unsigned level, unsigned format, uint32_t bytes, const void *data, unsigned bound);
void gangstar_atlas_stream_trace_upload(unsigned level, unsigned format, unsigned width, unsigned height,
    uint32_t bytes, const void *data, unsigned bound);
#endif
#include "gangstar_asset_perf.h"
#include "utils/logger.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
static atomic_int frame_thread;
#ifdef GANGSTAR_UPLOAD_STAGES
#include <malloc.h>
#include <stdio.h>
#include "gangstar_texture_fault.h"
extern void gangstar_texture_census(unsigned[6]) __attribute__((weak));
extern void gangstar_texture_alloc_census(uint64_t[12],uint64_t[5]) __attribute__((weak));
extern void gangstar_gc_census(uint64_t[9]) __attribute__((weak));
static RioTextureFault texture_fault;
static const char *texture_fault_name;
static const char *texture_upload_name;
const char *gangstar_texture_upload_scope(const char *name) {
    const char *previous=texture_upload_name;texture_upload_name=name;return previous;
}
const char *gangstar_texture_fault_scope(const char *name) {
    const char *previous=texture_fault_name;
    texture_fault_name=name;
    // A selected GL slot must never outlive the native upload scope: the slot
    // can be deleted/reused on the next load.
    if (!name) texture_fault.selected=0;
    return previous;
}
int gangstar_texture_fault_inject(const void *texture,int level,unsigned w,unsigned h) {
    if (atomic_load_explicit(&frame_thread,memory_order_relaxed)!=sceKernelGetThreadId()) return 0;
    int first=texture_fault.armed;
    int fail=rio_texture_fault(&texture_fault,texture_fault_name,(uintptr_t)texture,level,w,h);
    if (fail && first)
        l_warn("RIO_TEXTURE_FAULT injected=1 texture=%p level=%d name=%s",texture,level,texture_fault_name);
    return fail;
}
#endif
static GangstarAssetPerf stats;
static unsigned frame_number=(unsigned)-1;
#ifdef GANGSTAR_UPLOAD_STAGES
void gangstar_texture_large_entry(unsigned slot,const void *texture,const void *data,size_t bytes,unsigned w,unsigned h,unsigned format,unsigned mips,int pool,unsigned age,unsigned flags) {
    l_info("RIO_TEXTURE_LARGE frame=%u slot=%u texture=%p data=%p usable_bytes=%u width=%u height=%u format=0x%x mips=%u pool=%d age_frames=%u flags=%u",
        frame_number,slot,texture,data,(unsigned)bytes,w,h,format,mips,pool,age,flags);
}
void gangstar_texture_live_entry(unsigned slot,const void *texture,const void *data,size_t bytes,unsigned w,unsigned h,unsigned format,unsigned mips,int pool,unsigned age,unsigned flags) {
    l_info("RIO_TEXTURE_LIVE frame=%u slot=%u texture=%p data=%p usable_bytes=%u width=%u height=%u format=0x%x mips=%u pool=%d age_frames=%u flags=%u",
        frame_number,slot,texture,data,(unsigned)bytes,w,h,format,mips,pool,age,flags);
}
void gangstar_texture_base_uploaded(const void *texture,const void *data,unsigned w,unsigned h,unsigned format) {
    if (w<1024 || h<1024 || atomic_load_explicit(&frame_thread,memory_order_relaxed)!=sceKernelGetThreadId()) return;
    l_info("RIO_TEXTURE_BASE frame=%u texture=%p data=%p width=%u height=%u format=0x%x name=%s",
        frame_number,texture,data,w,h,format,texture_upload_name?texture_upload_name:
            (texture_fault_name?texture_fault_name:"(no_upload_scope)"));
}
#endif
void gangstar_texture_prefix_fallback(const void *texture,int level,unsigned kept) {
    static atomic_uint reported;
    if (atomic_fetch_add(&reported,1)<32)
        l_warn("RIO_TEXTURE_PREFIX_FALLBACK texture=%p rejected_level=%d kept_levels=%u",texture,level,kept);
}
void gangstar_texture_alloc_failure(const void *texture,int level,unsigned width,unsigned height,size_t required) {
    static atomic_uint reported;
    if (atomic_fetch_add(&reported,1) < 32) {
        l_error("RIO_TEXTURE_OOM texture=%p level=%d width=%u height=%u required=%u",
            texture,level,width,height,(unsigned)required);
#ifdef GANGSTAR_UPLOAD_STAGES
        GANGSTAR_GL_SYNC();
#if defined(__GLIBC__)
        struct mallinfo2 heap=mallinfo2();
#else
        struct mallinfo heap=mallinfo();
#endif
        l_warn("RIO_TEXTURE_OOM_SPACE frame=%u required=%u vram_free=%u ram_free=%u physical_free=%u heap_free=%u heap_free_chunks=%u heap_top_free=%u name=%s",
            frame_number,(unsigned)required,(unsigned)vglMemFree(VGL_MEM_VRAM),
            (unsigned)vglMemFree(VGL_MEM_RAM),(unsigned)vglMemFree(VGL_MEM_SLOW),
            (unsigned)heap.fordblks,(unsigned)heap.ordblks,(unsigned)heap.keepcost,
            texture_upload_name?texture_upload_name:(texture_fault_name?texture_fault_name:"(no_upload_scope)"));
#endif
    }
}
void gangstar_upload_layout_error(int level,unsigned base_w,unsigned base_h,unsigned w,unsigned h) {
    static atomic_uint reported;
    if (atomic_fetch_add(&reported,1) < 16)
        l_error("RIO_UPLOAD_LAYOUT_REJECT frame=%u level=%d base=%ux%u incoming=%ux%u",
            frame_number,level,base_w,base_h,w,h);
}
static struct { unsigned frame,level,width,height,pool; size_t available,required,reserved,pool_free; } upload_failures[64];
static unsigned upload_failure_count, upload_failure_dropped;
static unsigned alpha_discard_calls;
static uint64_t alpha_discard_bytes;
void gangstar_alpha_discard(size_t bytes) {
#ifdef GANGSTAR_RELEASE_BUILD
    (void)bytes;return;
#endif
    if (atomic_load_explicit(&frame_thread,memory_order_relaxed)!=sceKernelGetThreadId()) return;
    ++alpha_discard_calls; alpha_discard_bytes+=bytes;
}
#ifdef GANGSTAR_UPLOAD_STAGES
static struct { unsigned frame,api; GLint level,format; GLenum type,source_format; GLsizei width,height;
    unsigned null_data; uintptr_t caller; uint64_t us; } upload_calls[64];
static unsigned upload_call_count,upload_call_dropped;
static void upload_call(unsigned api,uint64_t began,uint64_t elapsed,GLint level,GLint format,
    GLenum type,GLenum source_format,GLsizei width,GLsizei height,const void *data,uintptr_t caller) {
    if(!began || elapsed<2000)return;
    if(upload_call_count==64){++upload_call_dropped;return;}
    upload_calls[upload_call_count++]=(__typeof__(upload_calls[0])){
        frame_number,api,level,format,type,source_format,width,height,data==NULL,caller,elapsed};
}
#else
#define upload_call(...) ((void)0)
#endif
void gangstar_asset_frame(void) {
    ++frame_number;
    atomic_store_explicit(&frame_thread, sceKernelGetThreadId(), memory_order_relaxed);
#if defined(GANGSTAR_UPLOAD_STAGES) && defined(DATA_PATH)
    static int checked_fault;
    if (!checked_fault) {
        checked_fault=1;
        FILE *f=fopen(DATA_PATH "texture-oom.once","rb");
        if (f) {
            char request[8]={0};size_t n=fread(request,1,sizeof(request),f);fclose(f);
            if (n==5 && !memcmp(request,"mip5\n",5) && !remove(DATA_PATH "texture-oom.once")) {
                texture_fault.armed=1;
                l_warn("RIO_TEXTURE_FAULT armed=1 mode=large_lightmap_mip_tail one_shot=1");
            }
        }
    }
#endif
    stats = (GangstarAssetPerf){0};
}
GangstarAssetPerf gangstar_asset_stats(void) { return stats; }
static uint64_t start(void) {
#ifdef GANGSTAR_RELEASE_BUILD
    return 0;
#endif
    return atomic_load_explicit(&frame_thread, memory_order_relaxed) == sceKernelGetThreadId()
        ? sceKernelGetProcessTimeWide() : 0;
}
void gangstar_asset_sample(unsigned kind, uint64_t us, uint64_t bytes) {
#ifdef GANGSTAR_RELEASE_BUILD
    (void)kind;(void)us;(void)bytes;return;
#endif
    if (kind >= RIO_ASSET_KINDS ||
        atomic_load_explicit(&frame_thread, memory_order_relaxed) != sceKernelGetThreadId()) return;
    ++stats.calls[kind]; stats.us[kind] += us; stats.bytes[kind] += bytes;
}
static uint64_t finish(unsigned kind, uint64_t began, uint64_t bytes) {
    if(!began)return 0;
    uint64_t elapsed=sceKernelGetProcessTimeWide()-began;
    gangstar_asset_sample(kind,elapsed,bytes);return elapsed;
}
static void texture_level(uint64_t began, GLint level, GLsizei width, GLsizei height) {
    if (!began) return;
    if (level == 0) ++stats.base_uploads;
    else if (level > 0) ++stats.mip_uploads;
    if (width > 0 && (unsigned)width > stats.max_width) stats.max_width = width;
    if (height > 0 && (unsigned)height > stats.max_height) stats.max_height = height;
}
// The native CTexture::updateData calls glGetError() immediately after every
// per-level upload and permanently marks the whole texture as failed
// (flags byte +0x38 |= 0x10, ELF 0x882750..0x882760) when it returns
// anything. vitaGL keeps a single sticky error that is only cleared by
// glGetError(), so an unrelated earlier call that set an error and was never
// read gets blamed on the next streamed texture -- typically the high-res
// lightmap being loaded next to the player -- which is then drawn as
// green/pink scenery until it is reloaded. Discard any stale error before
// each upload so the native check only sees errors from that upload itself.
static atomic_uint stale_gl_errors;
static void discard_stale_gl_error(const char *api) {
    GANGSTAR_GL_SYNC();   // every upload wrapper starts here
    GLenum stale = glGetError();
    if (stale == GL_NO_ERROR) return;
    unsigned seen = atomic_fetch_add_explicit(&stale_gl_errors, 1, memory_order_relaxed);
    if (seen < 8)
        l_warn("RIO_STALE_GL_ERROR error=0x%x discarded_before=%s count=%u",
            (unsigned)stale, api, seen + 1);
}
unsigned gangstar_stale_gl_errors(void) {
    return atomic_load_explicit(&stale_gl_errors, memory_order_relaxed);
}
void gangstar_generate_mipmap(GLenum target) {
    uint64_t began = start();
    discard_stale_gl_error("glGenerateMipmap");
    glGenerateMipmap(target);
    if (began) ++stats.mip_generations;
    uint64_t elapsed=finish(RIO_ASSET_TEXTURE,began,0);(void)elapsed;
    upload_call(2,began,elapsed,0,0,0,0,0,0,NULL,(uintptr_t)__builtin_return_address(0));
}
void gangstar_tex_image(GLenum target, GLint level, GLint format, GLsizei width,
    GLsizei height, GLint border, GLenum source_format, GLenum type, const void *data) {
    uint64_t began = start();
    discard_stale_gl_error("glTexImage2D");
    glTexImage2D(target, level, format, width, height, border, source_format, type, data);
    texture_level(began, level, width, height);
    uint64_t elapsed=finish(RIO_ASSET_TEXTURE,began,0);(void)elapsed;
    upload_call(0,began,elapsed,level,format,type,source_format,width,height,data,(uintptr_t)__builtin_return_address(0));
}
void gangstar_tex_sub_image(GLenum target, GLint level, GLint x, GLint y, GLsizei width,
    GLsizei height, GLenum format, GLenum type, const void *data) {
    uint64_t began = start();
    discard_stale_gl_error("glTexSubImage2D");
    glTexSubImage2D(target, level, x, y, width, height, format, type, data);
    texture_level(began, level, width, height);
    uint64_t elapsed=finish(RIO_ASSET_TEXTURE,began,0);(void)elapsed;
    upload_call(1,began,elapsed,level,format,type,format,width,height,data,(uintptr_t)__builtin_return_address(0));
}
void gangstar_compressed_tex_image(GLenum target, GLint level, GLenum format, GLsizei width,
    GLsizei height, GLint border, GLsizei size, const void *data) {
    uint64_t began = start();
    discard_stale_gl_error("glCompressedTexImage2D");
    glCompressedTexImage2D(target, level, format, width, height, border, size, data);
#ifdef GANGSTAR_ATLAS_STREAMING
#ifdef GANGSTAR_GL_QUEUE
    if (!gangstar_glq_is_worker())   // queued: noted when recorded, with the engine's own copy
#endif
    {
#ifndef GANGSTAR_RELEASE_BUILD
    { GLint traced = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &traced);
      gangstar_atlas_stream_trace_upload((unsigned)level, format, (unsigned)width, (unsigned)height,
          size > 0 ? (uint32_t)size : 0, data, (unsigned)traced); }
#endif
    if (!level && format == 0x8d64 && target == GL_TEXTURE_2D && size > 0) {
        GLint bound = 0; glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        gangstar_atlas_stream_uploaded(0, format, (uint32_t)size, data, (unsigned)bound);
    }
    }
#endif
    texture_level(began, level, width, height);
    uint64_t elapsed=finish(RIO_ASSET_TEXTURE,began,size>0?(uint64_t)size:0);(void)elapsed;
    if(format!=0x8d64) {
        upload_call(3,began,elapsed,level,format,0,format,width,height,data,(uintptr_t)__builtin_return_address(0));
    }
}
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
unsigned rio_inflate_frame_us; int gangstar_wait_is_main(void);
#endif
int gangstar_inflate(z_streamp stream, int flush) {
    uint64_t began = start();
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
    const uint64_t inflate_began = sceKernelGetProcessTimeWide();
#endif
    uInt before = stream ? stream->avail_out : 0;
    int result = inflate(stream, flush);
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
    if (gangstar_wait_is_main()) rio_inflate_frame_us += (unsigned)(sceKernelGetProcessTimeWide() - inflate_began);
#endif
    uint64_t bytes = stream && stream->avail_out <= before ? before - stream->avail_out : 0;
    finish(RIO_ASSET_ZLIB, began, bytes);
    return result;
}
int gangstar_uncompress(Bytef *destination, uLongf *length, const Bytef *source, uLong size) {
    uint64_t began = start();
    int result = uncompress(destination, length, source, size);
    finish(RIO_ASSET_ZLIB, began, result == Z_OK && length ? *length : 0);
    return result;
}

// Optional vitaGL internal stage callbacks. No logging/allocations here.
uint64_t gangstar_upload_clock(void) { return start(); }
void gangstar_upload_stage(unsigned kind,uint64_t began,uint64_t bytes) {
    if (!began) return;
    static const unsigned kinds[]={RIO_ASSET_ETC_FREE,RIO_ASSET_ETC_ALLOC,RIO_ASSET_ETC_SWIZZLE,RIO_ASSET_ETC_SETUP,RIO_ASSET_ETC_RESERVE,RIO_ASSET_ETC_REUSE,RIO_ASSET_ETC_FALLBACK,RIO_ASSET_ETC_MIGRATED,RIO_ASSET_ETC_NO_ROOM};
    if (kind<sizeof(kinds)/sizeof(*kinds)) finish(kinds[kind],began,bytes);
}

void gangstar_upload_fallback(unsigned level,unsigned width,unsigned height,size_t available,
    size_t required,size_t reserved,unsigned pool,size_t pool_free) {
    if (atomic_load_explicit(&frame_thread,memory_order_relaxed)!=sceKernelGetThreadId()) return;
    if (upload_failure_count==64) { ++upload_failure_dropped; return; }
    upload_failures[upload_failure_count++]=(__typeof__(upload_failures[0])){
        frame_number,level,width,height,pool,available,required,reserved,pool_free};
}
void gangstar_lightmap_pool_report(void) __attribute__((weak));
void gangstar_upload_report(void) {
#ifdef GANGSTAR_UPLOAD_STAGES
    static uint64_t next_census;
    uint64_t now = sceKernelGetProcessTimeWide();
    if (gangstar_texture_census && now >= next_census) {
        unsigned counts[6];
        GANGSTAR_GL_SYNC();
        gangstar_texture_census(counts);
#if defined(__GLIBC__)
        struct mallinfo2 heap = mallinfo2();
#else
        struct mallinfo heap = mallinfo();
#endif
        l_info("RIO_TEXTURE_MEMORY frame=%u slots=%u incomplete=%u valid=%u null_data=%u mipmapped=%u attached=%u heap_used=%u heap_free=%u vram_free=%u ram_free=%u physical_free=%u",
            frame_number,counts[0],counts[1],counts[2],counts[3],counts[4],counts[5],
            (unsigned)heap.uordblks,(unsigned)heap.fordblks,
            (unsigned)vglMemFree(VGL_MEM_VRAM),(unsigned)vglMemFree(VGL_MEM_RAM),
            (unsigned)vglMemFree(VGL_MEM_SLOW));
        if (gangstar_lightmap_pool_report) gangstar_lightmap_pool_report();
        next_census = now + 10000000u;
        if (gangstar_texture_alloc_census) {
            uint64_t live[12],pools[5];gangstar_texture_alloc_census(live,pools);
            l_info("RIO_TEXTURE_BYTES frame=%u objects=%llu allocations=%llu usable_bytes=%llu etc_bytes=%llu large_etc_allocations=%llu large_etc_bytes=%llu other_bytes=%llu dirty_allocations=%llu borrowed=%llu unknown=%llu table_full=%llu aliases=%llu vram_bytes=%llu ram_bytes=%llu physical_bytes=%llu dialog_bytes=%llu newlib_bytes=%llu",
                frame_number,(unsigned long long)live[0],(unsigned long long)live[1],(unsigned long long)live[2],
                (unsigned long long)live[3],(unsigned long long)live[4],(unsigned long long)live[5],
                (unsigned long long)live[6],(unsigned long long)live[7],(unsigned long long)live[8],
                (unsigned long long)live[9],(unsigned long long)live[10],(unsigned long long)live[11],
                (unsigned long long)pools[0],(unsigned long long)pools[1],(unsigned long long)pools[2],
                (unsigned long long)pools[3],(unsigned long long)pools[4]);
        }
        if (gangstar_gc_census) {
            uint64_t gc[9];gangstar_gc_census(gc);
            l_info("RIO_GC_MEMORY frame=%u cycles=%llu elapsed_us=%llu worst_us=%llu released=%llu pending=%llu pending_usable_bytes=%llu peak_enqueued=%llu pending_render_targets=%llu unknown_pending=%llu mode=single_thread retirement_slots=4",
                frame_number,(unsigned long long)gc[0],(unsigned long long)gc[1],
                (unsigned long long)gc[2],(unsigned long long)gc[3],(unsigned long long)gc[4],
                (unsigned long long)gc[5],(unsigned long long)gc[6],(unsigned long long)gc[7],(unsigned long long)gc[8]);
        }
    }
#endif
    if(alpha_discard_calls) { l_info("RIO_ALPHA_OVERWRITE calls=%u avoided_copy_bytes=%llu",alpha_discard_calls,(unsigned long long)alpha_discard_bytes); }
    alpha_discard_calls=0; alpha_discard_bytes=0;
#ifdef GANGSTAR_UPLOAD_STAGES
    static const char *const apis[]={"tex_image","tex_sub_image","generate_mipmap","compressed_image"};
    for(unsigned i=0;i<upload_call_count;++i){
        __typeof__(upload_calls[0]) e=upload_calls[i];(void)e;(void)apis;
        l_info("RIO_UPLOAD_CALL frame=%u api=%s elapsed_us=%llu level=%d format=0x%x source_format=0x%x type=0x%x width=%d height=%d null_data=%u caller=0x%x",
            e.frame,apis[e.api],(unsigned long long)e.us,e.level,e.format,e.source_format,e.type,e.width,e.height,e.null_data,(unsigned)e.caller);
    }
    if(upload_call_dropped){l_info("RIO_UPLOAD_CALL dropped=%u",upload_call_dropped);}
    upload_call_count=upload_call_dropped=0;
#endif
    for (unsigned i=0;i<upload_failure_count;++i) {
        __typeof__(upload_failures[0]) e=upload_failures[i]; (void)e;
        l_info("RIO_UPLOAD_FALLBACK frame=%u level=%u width=%u height=%u available=%u required=%u reserved=%u pool=%u pool_free=%u",
            e.frame,e.level,e.width,e.height,(unsigned)e.available,(unsigned)e.required,
            (unsigned)e.reserved,e.pool,(unsigned)e.pool_free);
    }
    if (upload_failure_dropped) { l_info("RIO_UPLOAD_FALLBACK dropped=%u",upload_failure_dropped); }
    upload_failure_count=upload_failure_dropped=0;
}
