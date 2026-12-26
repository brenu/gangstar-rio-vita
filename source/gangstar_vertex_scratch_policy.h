#ifndef GANGSTAR_VERTEX_SCRATCH_POLICY_H
#define GANGSTAR_VERTEX_SCRATCH_POLICY_H
#include <stdint.h>
#include <stddef.h>
#define RIO_SCRATCH_RECORDS 256u
// position/pinned: a queued draw reads the block until the GL worker has
// consumed its ring up to `position` (see rio_late_*).
typedef struct {uintptr_t begin,end;uint32_t position,pinned;} RioScratchRecord;
typedef struct {RioScratchRecord slots[RIO_SCRATCH_RECORDS];unsigned count,peak,overflow;} RioScratchRegistry;
static inline void rio_scratch_add(RioScratchRegistry *r,uintptr_t p,size_t bytes) {
 if(!p || !bytes)return;
 if(bytes>UINTPTR_MAX-p){r->overflow=1;return;}
 unsigned i;
 for(i=0;i<r->count;++i)if(r->slots[i].begin==p)break;
 if(i==RIO_SCRATCH_RECORDS){r->overflow=1;return;}
 r->slots[i]=(RioScratchRecord){.begin=p,.end=p+bytes};
 if(i==r->count)++r->count;
 if(r->count>r->peak)r->peak=r->count;
}
static inline void rio_scratch_remove(RioScratchRegistry *r,uintptr_t p) {
 for(unsigned i=0;i<r->count;++i)if(r->slots[i].begin==p){r->slots[i]=r->slots[--r->count];return;}
}
static inline int rio_scratch_lookup(const RioScratchRegistry *r,uintptr_t p,uintptr_t *end) {
 if(r->overflow)return -1;
 for(unsigned i=0;i<r->count;++i)if(p>=r->slots[i].begin && p<r->slots[i].end){*end=r->slots[i].end;return 1;}
 return 0;
}
static inline RioScratchRecord *rio_scratch_find(RioScratchRegistry *r,uintptr_t p) {
 if(r->overflow)return 0;
 for(unsigned i=0;i<r->count;++i)if(p>=r->slots[i].begin && p<r->slots[i].end)return &r->slots[i];
 return 0;
}
/* Late releases: blocks the engine has released while a queued draw still
 * reads them. Released to the engine's heap, oldest first, once consumed. */
#define RIO_LATE_RECORDS 128u
typedef struct {uintptr_t heap,begin,end;uint32_t position;} RioLateRelease;
typedef struct {RioLateRelease slots[RIO_LATE_RECORDS];unsigned head,count;} RioLateReleases;
static inline int rio_late_pending(uint32_t position,uint32_t consumed) {return (int32_t)(position-consumed)>0;}
static inline int rio_late_push(RioLateReleases *l,RioLateRelease r) {
 if(l->count==RIO_LATE_RECORDS)return 0;
 l->slots[(l->head+l->count++)%RIO_LATE_RECORDS]=r;return 1;
}
static inline int rio_late_pop(RioLateReleases *l,uint32_t consumed,RioLateRelease *out) {
 // Not by queue order alone: positions follow the draws, releases need not.
 for(unsigned i=0;i<l->count;++i) {
  RioLateRelease *s=&l->slots[(l->head+i)%RIO_LATE_RECORDS];
  if(rio_late_pending(s->position,consumed))continue;
  *out=*s;*s=l->slots[l->head];l->head=(l->head+1)%RIO_LATE_RECORDS;--l->count;return 1;
 }
 return 0;
}
static inline int rio_late_lookup(const RioLateReleases *l,uintptr_t p,uintptr_t *end) {
 for(unsigned i=0;i<l->count;++i) {
  const RioLateRelease *s=&l->slots[(l->head+i)%RIO_LATE_RECORDS];
  if(p>=s->begin && p<s->end){*end=s->end;return 1;}
 }
 return 0;
}
#endif
