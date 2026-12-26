#include "gangstar_vertex_scratch.h"
#include "gangstar_vertex_scratch_policy.h"
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <so_util/so_util.h>
#include <kubridge.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
extern so_module so_mod;
static RioScratchRegistry registry,retired;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static atomic_int ready;
static unsigned additions,removals,hits,retired_hits;
#ifndef GANGSTAR_RELEASE_BUILD
static atomic_uint generation;
unsigned gangstar_vertex_scratch_generation(void) {return atomic_load_explicit(&generation,memory_order_relaxed);}
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/clib.h>
#include <stdlib.h>
int gangstar_wait_is_main(void);
// Native temporary heap volume: sizing for a frame-lifetime GPU ring.
static struct {uint64_t bytes;unsigned calls,main_calls,outside;size_t live,peak_live,frame,peak_frame;} heap_stats;
/* Where vitaGL's per-draw vertex copies come from, by the rule that made
 * them: 1 = small client draw (64 KB or less, any memory), 2 = temporary heap
 * or stack data. Counted on the draw thread; cheap enough to leave on. */
static struct {unsigned spans;uint64_t bytes;} copy_rules[3];
/* Snapshot bytes by the material of the last IVideoDriver::setMaterial
 * (set by the native startup probe), to find which meshes the copied client
 * vertex data belongs to. Draw thread only; the name is the material's shared
 * string (material +28, characters from +4). */
uintptr_t gangstar_draw_material;
static struct {uintptr_t material;uint32_t renderer;unsigned spans;uint64_t bytes;char name[40];} copy_materials[256];
static unsigned copy_material_other_spans;static uint64_t copy_material_other_bytes;
static void copy_material_note(uintptr_t bytes) {
 uintptr_t m=gangstar_draw_material;
 for(unsigned i=0;i<256;++i) {
  if(copy_materials[i].material==(m?m:1)){++copy_materials[i].spans;copy_materials[i].bytes+=bytes;return;}
  if(!copy_materials[i].material) {
   // New entry: the material is in use right now, so its name can be read.
   char *name=copy_materials[i].name;name[0]=0;copy_materials[i].renderer=0;
   if(m) {
    uintptr_t shared=*(const uintptr_t *)(m+28);copy_materials[i].renderer=*(const uint32_t *)(m+4);
    if(shared){const char *t=(const char *)(shared+4);unsigned k=0;while(k<sizeof(copy_materials[i].name)-1 && t[k]>=32 && t[k]<127){name[k]=t[k];++k;}name[k]=0;}
   }
   copy_materials[i].material=m?m:1;copy_materials[i].spans=1;copy_materials[i].bytes=bytes;return;
  }
 }
 ++copy_material_other_spans;copy_material_other_bytes+=bytes;
}
static void copy_material_report(void) {
 static typeof(copy_materials) c;// 16 KB: not on the reporting thread's stack
 pthread_mutex_lock(&lock);memcpy(c,copy_materials,sizeof(c));memset(copy_materials,0,sizeof(copy_materials));
 unsigned os=copy_material_other_spans;uint64_t ob=copy_material_other_bytes;copy_material_other_spans=0;copy_material_other_bytes=0;
 pthread_mutex_unlock(&lock);
 for(unsigned shown=0;shown<10;++shown) {
  unsigned best=256;
  for(unsigned i=0;i<256;++i)if(c[i].material && (best==256 || c[i].bytes>c[best].bytes))best=i;
  if(best==256)break;
  if(c[best].material>1)
   l_info("RIO_COPY_MATERIAL material=%p renderer=0x%08x spans=%u bytes=%llu name=%s",(void *)c[best].material,(unsigned)c[best].renderer,
    c[best].spans,(unsigned long long)c[best].bytes,c[best].name[0]?c[best].name:"?");
  else l_info("RIO_COPY_MATERIAL material=none spans=%u bytes=%llu",c[best].spans,(unsigned long long)c[best].bytes);
  c[best].material=0;
 }
 if(os)l_info("RIO_COPY_MATERIAL other_spans=%u other_bytes=%llu",os,(unsigned long long)ob);
}
/* Large temporary allocations (32 KB or more) and the game return addresses
 * found on the stack when they were made, so a copied temporary-heap span can
 * be traced to the code that built it. Under the lock. */
#define RIO_BIG_ALLOCS 32
#define RIO_BIG_CHAIN 6
static struct {uintptr_t begin,end;uint32_t chain[RIO_BIG_CHAIN];} big_allocs[RIO_BIG_ALLOCS];
static unsigned big_alloc_next;
static struct {uint32_t chain[RIO_BIG_CHAIN];unsigned spans;uint64_t bytes;char name[24];} big_sites[16];
static int game_return(uint32_t v) {
 if(v&3 || v<so_mod.text_base+8 || v>=so_mod.text_base+so_mod.text_size)return 0;
 uint32_t prev=*(const uint32_t *)(v-4);
 return ((prev>>24)&0xf)==0xb || (prev&0x0ffffff0)==0x012fff30 || *(const uint32_t *)(v-8)==0xe1a0e00f;
}
static void big_alloc_note(uintptr_t result,size_t bytes,uint32_t lr,const uint32_t *sp) {
 typeof(big_allocs[0]) *a=&big_allocs[big_alloc_next];big_alloc_next=(big_alloc_next+1)%RIO_BIG_ALLOCS;
 a->begin=result;a->end=result+bytes;memset(a->chain,0,sizeof(a->chain));
 unsigned n=0;a->chain[n++]=lr;
 for(unsigned i=0;i<128 && n<RIO_BIG_CHAIN;++i)if(game_return(sp[i]) && sp[i]!=a->chain[n-1])a->chain[n++]=sp[i];
}
static void big_site_note(uintptr_t begin,uintptr_t bytes) {
 for(unsigned i=0;i<RIO_BIG_ALLOCS;++i) {
  if(begin<big_allocs[i].begin || begin>=big_allocs[i].end)continue;
  const uint32_t *chain=big_allocs[i].chain;
  for(unsigned j=0;j<16;++j) {
   if(!big_sites[j].spans) {
    memcpy(big_sites[j].chain,chain,sizeof(big_sites[j].chain));
    uintptr_t m=gangstar_draw_material;big_sites[j].name[0]=0;
    if(m){uintptr_t shared=*(const uintptr_t *)(m+28);if(shared){const char *t=(const char *)(shared+4);unsigned k=0;while(k<sizeof(big_sites[j].name)-1 && t[k]>=32 && t[k]<127){big_sites[j].name[k]=t[k];++k;}big_sites[j].name[k]=0;}}
   }
   if(!memcmp(big_sites[j].chain,chain,sizeof(big_sites[j].chain))){++big_sites[j].spans;big_sites[j].bytes+=bytes;return;}
  }
  return;
 }
}
static void big_site_report(void) {
 pthread_mutex_lock(&lock);typeof(big_sites) b;memcpy(b,big_sites,sizeof(b));memset(big_sites,0,sizeof(big_sites));pthread_mutex_unlock(&lock);
 for(unsigned j=0;j<16 && b[j].spans;++j)
  l_info("RIO_COPY_SITE spans=%u bytes=%llu material=%s chain=%x,%x,%x,%x,%x,%x",b[j].spans,(unsigned long long)b[j].bytes,b[j].name[0]?b[j].name:"?",
   (unsigned)b[j].chain[0],(unsigned)b[j].chain[1],(unsigned)b[j].chain[2],(unsigned)b[j].chain[3],(unsigned)b[j].chain[4],(unsigned)b[j].chain[5]);
}
// Copies made while the profiler's skybox scope is active (native profiler builds).
int gangstar_prof_scope_active(unsigned) __attribute__((weak));
static unsigned sky_spans;static uint64_t sky_bytes;
void gangstar_vertex_snapshot_attribute(uintptr_t begin,uintptr_t end,unsigned rule) {
 if(rule>2)rule=0;
 pthread_mutex_lock(&lock);
 if(gangstar_prof_scope_active && gangstar_prof_scope_active(0)){++sky_spans;sky_bytes+=end-begin;}
 ++copy_rules[rule].spans;copy_rules[rule].bytes+=end-begin;copy_material_note(end-begin);
 if(rule==2)big_site_note(begin,end-begin);
 pthread_mutex_unlock(&lock);
}
static void copy_rule_report(void) {
 pthread_mutex_lock(&lock);typeof(copy_rules) r;memcpy(r,copy_rules,sizeof(r));memset(copy_rules,0,sizeof(copy_rules));pthread_mutex_unlock(&lock);
 l_info("RIO_COPY_RULE small_spans=%u small_bytes=%llu preserve_spans=%u preserve_bytes=%llu unknown_spans=%u unknown_bytes=%llu",
  r[1].spans,(unsigned long long)r[1].bytes,r[2].spans,(unsigned long long)r[2].bytes,r[0].spans,(unsigned long long)r[0].bytes);
}
#endif
static uintptr_t (*original_alloc)(uintptr_t,int);
static void (*original_release)(uintptr_t,uintptr_t);
void gangstar_vertex_snapshot_failure(unsigned reason,const void *source,size_t bytes,
 uintptr_t limit,unsigned stride,unsigned vertices) {
 static unsigned reports;
 if(reports++<4)l_warn("RIO_SNAPSHOT_FAILURE reason=%u source=%p bytes=%u limit=%p stride=%u vertices=%u",reason,source,(unsigned)bytes,(void *)limit,stride,vertices);
}
#ifdef GANGSTAR_GL_QUEUE
/* The engine skins a mesh into a temporary block, draws it and releases it,
 * and the next mesh reuses the memory. Queued draws would have to copy the
 * block; instead its release waits until the GL worker has consumed the draw.
 * The heap is not thread safe: only the frame thread releases late blocks. */
#include <psp2/kernel/threadmgr.h>
#include "gangstar_glq.h"
static RioLateReleases late;
static struct {unsigned deferred,drained,peak;} late_stats;
int gangstar_vertex_scratch_live(uintptr_t pointer) {
 if(!atomic_load_explicit(&ready,memory_order_acquire))return 0;
 pthread_mutex_lock(&lock);int live=rio_scratch_find(&registry,pointer)!=0;pthread_mutex_unlock(&lock);
 return live;
}
void gangstar_vertex_scratch_pin(uintptr_t pointer,uint32_t position) {
 pthread_mutex_lock(&lock);
 RioScratchRecord *r=rio_scratch_find(&registry,pointer);
 if(r){r->position=position;r->pinned=1;}
 pthread_mutex_unlock(&lock);
}
void gangstar_vertex_scratch_release_late(void) {
 for(;late.count;) {
  RioLateRelease r;
  pthread_mutex_lock(&lock);int found=rio_late_pop(&late,gangstar_glq_consumed(),&r);pthread_mutex_unlock(&lock);
  if(!found)return;
  original_release(r.heap,r.begin);
 }
}
// Give the engine's heap back everything it would have had.
static void late_make_room(uintptr_t heap,int bytes) {
 const uintptr_t *h=(const uintptr_t *)heap;// begin, end, top
 if(!late.count || !h[0] || !gangstar_glq_is_frame_thread())return;
 gangstar_vertex_scratch_release_late();
 if(!late.count || h[2]+(unsigned)bytes+16u<=h[1])return;
 ++late_stats.drained;gangstar_glq_drain();gangstar_vertex_scratch_release_late();
}
void gangstar_vertex_scratch_late_report(unsigned frames) {
 l_warn("RIO_GLQ_LATE deferred_per_frame_x10=%u drained=%u peak=%u",late_stats.deferred*10/frames,late_stats.drained,late_stats.peak);
 memset(&late_stats,0,sizeof(late_stats));
}
#endif
static uintptr_t tracked_process_alloc(uintptr_t heap,int bytes) {
#ifdef GANGSTAR_GL_QUEUE
 late_make_room(heap,bytes);
#endif
#ifndef GANGSTAR_RELEASE_BUILD
 uint32_t caller=(uint32_t)(uintptr_t)__builtin_return_address(0);
#endif
 uintptr_t result=original_alloc(heap,bytes);
 if(result && bytes>0) {
  pthread_mutex_lock(&lock);rio_scratch_add(&registry,result,(size_t)bytes);++additions;
#ifndef GANGSTAR_RELEASE_BUILD
  atomic_fetch_add_explicit(&generation,1,memory_order_relaxed);
  const uintptr_t *bounds=(const uintptr_t *)heap;
  ++heap_stats.calls;heap_stats.bytes+=(unsigned)bytes;
  if(gangstar_wait_is_main())++heap_stats.main_calls;
  if(result<bounds[0] || result>=bounds[1])++heap_stats.outside;
  heap_stats.live+=(unsigned)bytes;if(heap_stats.live>heap_stats.peak_live)heap_stats.peak_live=heap_stats.live;
  heap_stats.frame+=(unsigned)bytes;
  if(bytes>=32768){volatile uint32_t here;big_alloc_note(result,(size_t)bytes,caller,(const uint32_t *)&here);}
#endif
  pthread_mutex_unlock(&lock);
 }
 return result;
}
static void tracked_process_release(uintptr_t heap,uintptr_t pointer) {
 // Native render batching can retain the CPU pointer after its allocator
 // releases it. Keep only range metadata until frame end; never retain/free
 // the allocation itself. The draw snapshots the current valid GLES input.
 pthread_mutex_lock(&lock);
 const uintptr_t *bounds=(const uintptr_t *)heap;
 if(pointer<bounds[0] || pointer>=bounds[1]) {
  uintptr_t end=0;
  int found=rio_scratch_lookup(&registry,pointer,&end);
  if(found<0)retired.overflow=1;
  else if(found>0) {
   uintptr_t previous=0;
   if(rio_scratch_lookup(&retired,pointer,&previous)>0 && previous>end)end=previous;
   rio_scratch_add(&retired,pointer,end-pointer);
  }
 }
#ifndef GANGSTAR_RELEASE_BUILD
 {uintptr_t end=0;if(rio_scratch_lookup(&registry,pointer,&end)>0 && end-pointer<=heap_stats.live)heap_stats.live-=end-pointer;}
#endif
#ifdef GANGSTAR_GL_QUEUE
 RioScratchRecord *r=rio_scratch_find(&registry,pointer);
 int wait=0;
 if(r && r->begin==pointer && r->pinned && rio_late_pending(r->position,gangstar_glq_consumed())) {
  wait=rio_late_push(&late,(RioLateRelease){heap,r->begin,r->end,r->position})?1:-1;
  ++late_stats.deferred;if(late.count>late_stats.peak)late_stats.peak=late.count;
 }
#endif
 rio_scratch_remove(&registry,pointer);++removals;pthread_mutex_unlock(&lock);
#ifdef GANGSTAR_GL_QUEUE
 if(wait>0)return;
 if(wait<0)gangstar_glq_drain();// list full
#endif
 original_release(heap,pointer);
}
int gangstar_glq_owns(uintptr_t,uintptr_t *) __attribute__((weak));
int gangstar_vertex_extra_range(uintptr_t pointer,uintptr_t *end) {
 // GL worker copies live in normal cached memory: the GPU must never read them in place.
 if(gangstar_glq_owns && pointer && gangstar_glq_owns(pointer,end))return 1;
 if(!atomic_load_explicit(&ready,memory_order_acquire))return -1;
 pthread_mutex_lock(&lock);
 int result=rio_scratch_lookup(&registry,pointer,end);
 if(!result){result=rio_scratch_lookup(&retired,pointer,end);if(result>0)++retired_hits;}
#ifdef GANGSTAR_GL_QUEUE
 // The worker may draw after frame end cleared `retired`: still temporary memory.
 if(!result)result=rio_late_lookup(&late,pointer,end);
#endif
 if(result>0)++hits;
 pthread_mutex_unlock(&lock);return result;
}
void gangstar_vertex_scratch_frame_end(void) {
 pthread_mutex_lock(&lock);retired=(RioScratchRegistry){0};
#ifndef GANGSTAR_RELEASE_BUILD
 if(heap_stats.frame>heap_stats.peak_frame)heap_stats.peak_frame=heap_stats.frame;
 heap_stats.frame=0;
#endif
 pthread_mutex_unlock(&lock);
}
void gangstar_vertex_scratch_report(void) {
 pthread_mutex_lock(&lock);
 unsigned live=registry.count,peak=registry.peak,overflow=registry.overflow,a=additions,r=removals,h=hits,rh=retired_hits;
 additions=removals=hits=retired_hits=0;pthread_mutex_unlock(&lock);
 l_info("RIO_VERTEX_SCRATCH_TRACK ready=%u live=%u peak=%u overflow=%u allocated=%u released=%u hits=%u retired_hits=%u",atomic_load(&ready),live,peak,overflow,a,r,h,rh);
#ifndef GANGSTAR_RELEASE_BUILD
 pthread_mutex_lock(&lock);typeof(heap_stats) hs=heap_stats;
 heap_stats.bytes=0;heap_stats.calls=heap_stats.main_calls=heap_stats.outside=0;heap_stats.peak_live=heap_stats.live;heap_stats.peak_frame=0;
 pthread_mutex_unlock(&lock);
 l_info("RIO_SCRATCH_HEAP calls=%u main_calls=%u outside_heap=%u bytes=%llu peak_live=%u peak_frame_bytes=%u",
  hs.calls,hs.main_calls,hs.outside,(unsigned long long)hs.bytes,(unsigned)hs.peak_live,(unsigned)hs.peak_frame);
 extern void vglGetSnapshotDupStats(uint64_t *,uint64_t *,uint64_t *) __attribute__((weak));
 if(vglGetSnapshotDupStats) {
  uint64_t spans,same,unchanged;vglGetSnapshotDupStats(&spans,&same,&unchanged);
  l_info("RIO_SNAPSHOT_DUP spans=%llu repeated_bytes=%llu repeated_unchanged_bytes=%llu",
   (unsigned long long)spans,(unsigned long long)same,(unsigned long long)unchanged);
 }
 copy_rule_report();
 copy_material_report();
 big_site_report();
 if(gangstar_prof_scope_active) {
  pthread_mutex_lock(&lock);unsigned ss=sky_spans;uint64_t sb=sky_bytes;sky_spans=0;sky_bytes=0;pthread_mutex_unlock(&lock);
  l_info("RIO_COPY_SKY spans=%u bytes=%llu",ss,(unsigned long long)sb);
 }
#endif
}
#ifndef GANGSTAR_RELEASE_BUILD
/* Copy cost by destination memory type, for the snapshot path: vitaGL's pools
 * are uncached (USER_RW_UNCACHE, PHYCONT_NC); a cached GPU ring would need a
 * cache writeback (kuKernelFlushCaches) before the GPU reads it. */
static uint64_t bench_copy(void *dst,const void *src,size_t bytes,int flush,unsigned rounds) {
 uint64_t began=sceKernelGetProcessTimeWide();
 for(unsigned i=0;i<rounds;++i){sceClibMemcpy(dst,src,bytes);if(flush)kuKernelFlushCaches(dst,bytes);}
 return (sceKernelGetProcessTimeWide()-began)/rounds;
}

static void *bench_block(unsigned type,size_t size,SceUID *uid) {
 void *base=NULL;*uid=sceKernelAllocMemBlock("rio_copy_bench",type,size,NULL);
 if(*uid<0 || sceKernelGetMemBlockBase(*uid,&base)<0){if(*uid>=0)sceKernelFreeMemBlock(*uid);*uid=-1;return NULL;}
 return base;
}
static void gangstar_copy_bench(void) {
 const size_t bytes=256u*1024u,block=1024u*1024u;const unsigned rounds=16;
 uint8_t *src=malloc(bytes);if(!src)return;
 for(size_t i=0;i<bytes;++i)src[i]=(uint8_t)(i*131u);
 SceUID cached_id,uncached_id,phycont_id,cdram_id;
 void *cached=bench_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,block,&cached_id);
 void *uncached=bench_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,block,&uncached_id);
 void *phycont=bench_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,block,&phycont_id);
 void *cdram=bench_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,256u*1024u*4u,&cdram_id);
 uint64_t t_cdram=0;
 uint64_t t_cached=0,t_flush=0,t_uncached=0,t_phycont=0,t_read=0;
 if(cached){bench_copy(cached,src,bytes,0,1);t_cached=bench_copy(cached,src,bytes,0,rounds);t_flush=bench_copy(cached,src,bytes,1,rounds);}
 if(uncached){t_uncached=bench_copy(uncached,src,bytes,0,rounds);t_read=bench_copy(src,uncached,bytes,0,rounds);}
 if(phycont)t_phycont=bench_copy(phycont,src,bytes,0,rounds);
 if(cdram)t_cdram=bench_copy(cdram,src,bytes,0,rounds);
 if(cached_id>=0)sceKernelFreeMemBlock(cached_id);
 if(uncached_id>=0)sceKernelFreeMemBlock(uncached_id);
 if(phycont_id>=0)sceKernelFreeMemBlock(phycont_id);
 if(cdram_id>=0)sceKernelFreeMemBlock(cdram_id);
 free(src);
 l_info("RIO_COPY_BENCH bytes=%u to_cached_us=%llu to_cached_flushed_us=%llu to_uncached_us=%llu to_phycont_nc_us=%llu from_uncached_us=%llu",
  (unsigned)bytes,(unsigned long long)t_cached,(unsigned long long)t_flush,(unsigned long long)t_uncached,
  (unsigned long long)t_phycont,(unsigned long long)t_read);
 l_info("RIO_COPY_BENCH2 to_cdram_us=%llu",(unsigned long long)t_cdram);
}
#endif
void gangstar_vertex_scratch_install(void) {
 uintptr_t alloc=so_symbol(&so_mod,"_ZN6glitch4core18CProcessBufferHeap5allocEi");
 uintptr_t release=so_symbol(&so_mod,"_ZN6glitch4core18CProcessBufferHeap7releaseEPv");
 const uint32_t alloc_words[]={0xe92d4030,0xe5902000};
 const uint32_t release_words[]={0xe5903000,0xe1530001};
 uint32_t acode[6],rcode[6],literal[2]={0};
 if(!alloc || !release || memcmp((void *)alloc,alloc_words,8) || memcmp((void *)release,release_words,8) ||
    !rio_startup_trampoline(acode,alloc,alloc_words,literal) || !rio_startup_trampoline(rcode,release,release_words,literal)) {
  l_error("Vertex scratch tracking: unsupported native methods; copy-all fallback");return;
 }
 uintptr_t target=(so_mod.patch_head+3)&~(uintptr_t)3;
 size_t bytes=sizeof(acode)+sizeof(rcode);
 if(target<so_mod.patch_base || target>so_mod.patch_base+so_mod.patch_size || bytes>so_mod.patch_base+so_mod.patch_size-target) {
  l_error("Vertex scratch tracking: patch arena full; copy-all fallback");return;
 }
 so_mod.patch_head=target+bytes;
 memcpy((void *)target,acode,sizeof(acode));memcpy((void *)(target+sizeof(acode)),rcode,sizeof(rcode));
 kuKernelFlushCaches((void *)target,bytes);
 original_alloc=(void *)target;original_release=(void *)(target+sizeof(acode));
 hook_addr(alloc,(uintptr_t)tracked_process_alloc);kuKernelFlushCaches((void *)alloc,8);
 hook_addr(release,(uintptr_t)tracked_process_release);kuKernelFlushCaches((void *)release,8);
 atomic_store_explicit(&ready,1,memory_order_release);
 l_info("Vertex scratch tracking: native temporary allocations/releases installed");
#ifndef GANGSTAR_RELEASE_BUILD
 gangstar_copy_bench();
#endif
}
