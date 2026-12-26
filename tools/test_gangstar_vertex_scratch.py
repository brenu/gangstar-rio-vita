from pathlib import Path
import subprocess,os
s=Path('source/gangstar_vertex_scratch.c').read_text();a=s.index('static uintptr_t tracked_process_alloc(');b=s.index('\nvoid gangstar_vertex_scratch_report(',a)
prefix=r'''
#include "gangstar_vertex_scratch_policy.h"
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdatomic.h>
static RioScratchRegistry registry,retired;
static uintptr_t mock_heap[2]={0x1000,0x2000};
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned additions,removals,hits,retired_hits;
static atomic_int ready=1;
static atomic_uint allocated,freed;
static uintptr_t mock_alloc(uintptr_t heap,int bytes){assert(heap==(uintptr_t)mock_heap && bytes>0);atomic_fetch_add(&allocated,1);return (uintptr_t)malloc((size_t)bytes);}
static void mock_release(uintptr_t heap,uintptr_t p){assert(heap==(uintptr_t)mock_heap);uintptr_t end=0;pthread_mutex_lock(&lock);assert(!rio_scratch_lookup(&registry,p,&end));pthread_mutex_unlock(&lock);atomic_fetch_add(&freed,1);free((void *)p);}
static uintptr_t (*original_alloc)(uintptr_t,int)=mock_alloc;
static void (*original_release)(uintptr_t,uintptr_t)=mock_release;
'''
main=r'''
static void *worker(void *unused){(void)unused;for(unsigned i=0;i<4000;++i){
 int bytes=32+(int)(i%128);uintptr_t p=tracked_process_alloc((uintptr_t)mock_heap,bytes),end=0;assert(p);
 pthread_mutex_lock(&lock);assert(rio_scratch_lookup(&registry,p+(unsigned)bytes-1,&end)==1 && end==p+(unsigned)bytes);pthread_mutex_unlock(&lock);
 tracked_process_release((uintptr_t)mock_heap,p);
}return NULL;}
int main(void){
 RioScratchRegistry r={0};uintptr_t end=0;
 rio_scratch_add(&r,0x1000,64);assert(r.count==1 && rio_scratch_lookup(&r,0x103f,&end)==1 && end==0x1040);
 assert(!rio_scratch_lookup(&r,0x1040,&end));rio_scratch_remove(&r,0x1000);assert(!rio_scratch_lookup(&r,0x1000,&end));
 rio_scratch_add(&r,0x1000,16);rio_scratch_add(&r,0x1000,32);assert(r.count==1 && rio_scratch_lookup(&r,0x101f,&end)==1 && end==0x1020);
 r=(RioScratchRegistry){0};
 for(unsigned i=0;i<RIO_SCRATCH_RECORDS;++i)rio_scratch_add(&r,0x10000+i*1024,512);
 assert(!r.overflow && r.count==RIO_SCRATCH_RECORDS);
 rio_scratch_add(&r,0x800000,8);assert(r.overflow && rio_scratch_lookup(&r,0x10000,&end)==-1);
 r=(RioScratchRegistry){0};rio_scratch_add(&r,UINTPTR_MAX-3,8);assert(r.overflow);
 // Released overflow buffers remain classified for draws later this frame.
 uintptr_t q=tracked_process_alloc((uintptr_t)mock_heap,48);
 tracked_process_release((uintptr_t)mock_heap,q);
 assert(rio_scratch_lookup(&retired,q+47,&end)==1 && end==q+48);
 assert(gangstar_vertex_extra_range(q+47,&end)==1 && retired_hits==1);
 gangstar_vertex_scratch_frame_end();assert(!gangstar_vertex_extra_range(q,&end));
 additions=removals=0;atomic_store(&allocated,0);atomic_store(&freed,0);
 pthread_t threads[4];for(unsigned i=0;i<4;++i)assert(!pthread_create(&threads[i],NULL,worker,NULL));
 for(unsigned i=0;i<4;++i)assert(!pthread_join(threads[i],NULL));
 assert(registry.count==0 && !registry.overflow && registry.peak<=4 && additions==16000 && removals==16000);
 assert(atomic_load(&allocated)==16000 && atomic_load(&freed)==16000);
}
'''
p=Path('work/tests/vertex_scratch.c');p.write_text(prefix+s[a:b]+main)
for sanitize in (False,True):
 cmd=['cc','-std=c11','-O1' if sanitize else '-O2','-Wall','-Wextra','-Werror','-pthread','-DGANGSTAR_RELEASE_BUILD','-I','source']
 if sanitize:cmd+=['-fsanitize=address,undefined']
 subprocess.run(cmd+[str(p),'-o','work/tests/vertex_scratch'],check=True)
 subprocess.run(['work/tests/vertex_scratch'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
print('Native scratch: actual alloc/release forwarding, live and retired range lookup, frame-end expiry, registration before use, removal before free, exact boundaries, pointer reuse, overflow fallback and 16000 concurrent lifetimes passed (ASan/UBSan)')

# With the GL queue: releases of blocks a queued draw still reads wait for it.
a=s.index('#ifdef GANGSTAR_GL_QUEUE\n/* The engine skins')
code=s[a:b].replace('#include <psp2/kernel/threadmgr.h>\n','').replace('#include "gangstar_glq.h"\n','')
late_prefix=prefix.replace('mock_heap[2]={0x1000,0x2000}','mock_heap[3]={0x1000,0x2000,0x1000}')+r"""
#include <string.h>
#define l_warn(...) ((void)printf(__VA_ARGS__))
#include <stdio.h>
static uint32_t consumed;static unsigned drains;static uint32_t queued;
uint32_t gangstar_glq_consumed(void){return consumed;}
int gangstar_glq_is_frame_thread(void){return 1;}
void gangstar_glq_drain(void){++drains;consumed=queued;}
"""
late_main=r"""
int main(void){
 uintptr_t h=(uintptr_t)mock_heap,end=0;
 for(unsigned start=0;start<2;++start) {// second pass: positions wrap at 2^32
  consumed=start?0xfffffff0u:0;uint32_t t=consumed;unsigned f=atomic_load(&freed);
  uintptr_t x=tracked_process_alloc(h,64),y=tracked_process_alloc(h,64),z=tracked_process_alloc(h,64);
  assert(gangstar_vertex_scratch_live(x+63) && !gangstar_vertex_scratch_live(1));
  gangstar_vertex_scratch_pin(x+8,t+16);gangstar_vertex_scratch_pin(y,t+48);gangstar_vertex_scratch_pin(x,t+32);
  tracked_process_release(h,y);tracked_process_release(h,x);tracked_process_release(h,z);
  assert(atomic_load(&freed)==f+1 && late.count==2);          // only the undrawn block went at once
  gangstar_vertex_scratch_frame_end();
  assert(gangstar_vertex_extra_range(x+63,&end)==1 && end==x+64 && !gangstar_vertex_scratch_live(x));
  consumed=t+31;gangstar_vertex_scratch_release_late();assert(late.count==2);
  consumed=t+32;gangstar_vertex_scratch_release_late();assert(late.count==1 && atomic_load(&freed)==f+2);   // x, though released after y
  consumed=t+48;gangstar_vertex_scratch_release_late();assert(!late.count && atomic_load(&freed)==f+3);
 }
 // A block drawn and consumed before its release goes at once.
 uintptr_t p=tracked_process_alloc(h,16);gangstar_vertex_scratch_pin(p,consumed);tracked_process_release(h,p);assert(!late.count);
 // List full: the worker is waited for, nothing is lost.
 unsigned f=atomic_load(&freed);queued=consumed+8;
 for(unsigned i=0;i<RIO_LATE_RECORDS+1;++i){p=tracked_process_alloc(h,16);gangstar_vertex_scratch_pin(p,queued);tracked_process_release(h,p);}
 assert(drains==1);gangstar_vertex_scratch_release_late();assert(!late.count && atomic_load(&freed)==f+RIO_LATE_RECORDS+1);
 // Engine heap nearly full: late blocks return before the allocation.
 queued=consumed+8;p=tracked_process_alloc(h,16);gangstar_vertex_scratch_pin(p,queued);tracked_process_release(h,p);
 mock_heap[2]=0x1ff0;uintptr_t q=tracked_process_alloc(h,16);assert(drains==2 && !late.count);tracked_process_release(h,q);
 assert(!registry.count);
}
"""
p=Path('work/tests/vertex_scratch_late.c');p.write_text(late_prefix+code+late_main)
subprocess.run(['cc','-std=c11','-O1','-Wall','-Wextra','-Werror','-pthread','-DGANGSTAR_RELEASE_BUILD','-DGANGSTAR_GL_QUEUE','-fsanitize=address,undefined','-I','source',str(p),'-o','work/tests/vertex_scratch_late'],check=True)
subprocess.run(['work/tests/vertex_scratch_late'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
print('Native scratch with the GL queue: late release after consumption, out of order, position wrap, full list and full heap passed (ASan/UBSan)')
