#include "gangstar_archive_cache.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
static const char *archive="ux0:/data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb";
static char path[]="/tmp/rio-shared-XXXXXX";
static unsigned physical_opens;
static void *memory;
int __real_open(const char *,int,...);
int __wrap_open(const char *name,int flags,...) {
 assert(!strcmp(name,archive) && flags==O_RDONLY);++physical_opens;
 return __real_open(path,flags);
}
static unsigned physical_stats, physical_fstats;
int __real_stat(const char *, struct stat *);
int __wrap_stat(const char *name, struct stat *out) {
 ++physical_stats;
 return __real_stat(!strcmp(name,archive)?path:name,out);
}
int __real_fstat(int, struct stat *);
int __wrap_fstat(int fd, struct stat *out) { ++physical_fstats; return __real_fstat(fd,out); }
static pthread_t frame_thread;
static _Atomic size_t worker_largest, frame_largest;
ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __wrap_pread(int fd, void *buffer, size_t size, off_t offset) {
 _Atomic size_t *largest=pthread_equal(pthread_self(),frame_thread)?&frame_largest:&worker_largest;
 size_t seen=*largest; while(size>seen && !__atomic_compare_exchange_n((size_t *)largest,&seen,size,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
 return __real_pread(fd,buffer,size,offset);
}
static void *big_reader(void *argument) {
 // A worker's large read: correct bytes, sent to storage in bounded pieces.
 int fd=*(int *)argument;
 enum {BYTES=1024*1024};unsigned char *data=malloc(BYTES);assert(data);
 for(unsigned round=0;round<4;++round) {
  memset(data,0xee,BYTES);
  assert(gangstar_archive_pread(fd,data,BYTES,0)==BYTES);
  for(unsigned i=0;i<100;++i){unsigned value;memcpy(&value,data+4096*i,sizeof(value));assert(value==i+100);}
  for(unsigned i=400*1024;i<BYTES;i+=4093)assert(data[i]==0);
 }
 free(data);return NULL;
}
int sceKernelAllocMemBlock(const char *n,int t,size_t size,void *o){(void)n;(void)t;(void)o;memory=calloc(1,size);return memory?1:-1;}
int sceKernelGetMemBlockBase(int id,void **out){(void)id;*out=memory;return 0;}
int sceKernelFreeMemBlock(int id){(void)id;free(memory);return 0;}
void _log_print(int t,const char *fmt,...){(void)t;(void)fmt;}
static void *reader(void *argument) {
 int fd=*(int *)argument;
 for(unsigned i=0;i<100;++i) {
  unsigned value=0;
  assert(gangstar_archive_seek(fd,4096*i,SEEK_SET)==4096*i);
  assert(gangstar_archive_read(fd,&value,sizeof(value))==sizeof(value));
  assert(value==i+100);
 }
 return NULL;
}
int main(void) {
 int seed=mkstemp(path);assert(seed>=0);assert(!ftruncate(seed,2119380688));
 for(unsigned i=0;i<100;++i){unsigned value=i+100;assert(pwrite(seed,&value,sizeof(value),4096*i)==sizeof(value));}
 close(seed);gangstar_archive_init();
 enum {COUNT=96};FILE *streams[COUNT];int fds[COUNT];
 assert(gangstar_archive_open_shared("other")==-2);
 for(unsigned i=0;i<COUNT;++i) {
  fds[i]=gangstar_archive_open_shared(archive);assert(fds[i]>=0);
  streams[i]=gangstar_archive_stream(fdopen(fds[i],"rb"),archive,"rb");assert(streams[i]);
  assert(!setvbuf(streams[i],NULL,_IONBF,0));
  unsigned value=0;assert(!fseek(streams[i],4096*i,SEEK_SET));
  assert(fread(&value,1,sizeof(value),streams[i])==sizeof(value) && value==i+100);
  assert(ftell(streams[i])==(long)(4096*i+sizeof(value)));
  assert(gangstar_archive_fileno(streams[i])==fds[i]);
 }
 assert(physical_opens==1);
 // Shared opens and their stream wrapping were verified at the root: no per-open fstat.
 assert(physical_fstats<=1);
 // Repeat stats of an OBB path are answered from memory.
 struct stat first,again;unsigned stats_before=physical_stats;
 assert(!gangstar_archive_stat(archive,&first) && first.st_size==2119380688);
 for(unsigned i=0;i<50;++i){assert(!gangstar_archive_stat(archive,&again));assert(again.st_size==first.st_size && again.st_mtime==first.st_mtime);}
 assert(physical_stats==stats_before+1);
 assert(gangstar_archive_stat("ux0:/data/gangstarrio/other.obb",&again)==-2);
 assert(gangstar_archive_stat(NULL,&again)==-2);
 // A descriptor tracked by path only pays one size check, however often it is re-tracked.
 int direct=open(archive,O_RDONLY);assert(direct>=0);--physical_opens;   // not a shared open
 unsigned fstats_before=physical_fstats;
 for(unsigned i=0;i<10;++i)gangstar_archive_track(direct,archive,O_RDONLY);
 assert(physical_fstats==fstats_before+1);
 assert(!gangstar_archive_close(direct));
 // Frame-thread reads stay whole while workers read concurrently, without a lock.
 frame_thread=pthread_self();gangstar_archive_frame(1);
 int big_fds[3];pthread_t big[3];
 for(unsigned i=0;i<3;++i){big_fds[i]=gangstar_archive_open_shared(archive);assert(big_fds[i]>=0);
  assert(!pthread_create(&big[i],NULL,big_reader,&big_fds[i]));}
 int frame_fd=gangstar_archive_open_shared(archive);assert(frame_fd>=0);
 {enum {BYTES=768*1024};unsigned char *data=malloc(BYTES);assert(data);
  for(unsigned round=0;round<4;++round){
   assert(gangstar_archive_pread(frame_fd,data,BYTES,0)==BYTES);
   for(unsigned i=0;i<100;++i){unsigned value;memcpy(&value,data+4096*i,sizeof(value));assert(value==i+100);}
  }
  free(data);}
 for(unsigned i=0;i<3;++i){assert(!pthread_join(big[i],NULL));assert(!gangstar_archive_close(big_fds[i]));}
 assert(!gangstar_archive_close(frame_fd));
 assert(worker_largest>0 && worker_largest<=64*1024);
 assert(frame_largest>64*1024);
 pthread_t threads[8];
 for(unsigned i=0;i<8;++i)assert(!pthread_create(&threads[i],NULL,reader,&fds[i]));
 for(unsigned i=0;i<8;++i)assert(!pthread_join(threads[i],NULL));
 for(unsigned i=0;i<COUNT;i+=2)assert(!fclose(streams[i]));
 for(unsigned i=1;i<COUNT;i+=2) {
  unsigned value=0;assert(!fseek(streams[i],0,SEEK_SET));
  assert(fread(&value,1,sizeof(value),streams[i])==sizeof(value) && value==100);
  assert(!fclose(streams[i]));
 }
 // Stream pool: a closed shared stream is reused at position 0 with clean state.
 {
  FILE *a=gangstar_archive_stream(fdopen(gangstar_archive_open_shared(archive),"rb"),archive,"rb");assert(a);
  unsigned value=0;assert(!fseek(a,4096*3,SEEK_SET));assert(fread(&value,1,4,a)==4 && value==103);
  char tail[8];assert(!fseek(a,-2,SEEK_END));assert(fread(tail,1,8,a)==2 && feof(a));
  assert(gangstar_archive_pool_put(a)==1);
  assert(!gangstar_archive_pool_take("ux0:/data/gangstarrio/other.obb"));
  FILE *b=gangstar_archive_pool_take(archive);assert(b==a);
  assert(ftell(b)==0 && !feof(b) && !ferror(b));
  value=0;assert(fread(&value,1,4,b)==4 && value==100);
  assert(!fseek(b,4096*5,SEEK_SET));assert(fread(&value,1,4,b)==4 && value==105);
  assert(!gangstar_archive_pool_take(archive));            // taken: the pool is empty again
  assert(!gangstar_archive_pool_put(stdin));                // not an archive stream
  FILE *many[17];
  for(unsigned i=0;i<17;++i){many[i]=gangstar_archive_stream(fdopen(gangstar_archive_open_shared(archive),"rb"),archive,"rb");assert(many[i]);}
  unsigned kept=0;for(unsigned i=0;i<17;++i)if(gangstar_archive_pool_put(many[i]))kept++;else assert(!fclose(many[i]));
  assert(kept==16);
  for(unsigned i=0;i<16;++i){FILE *t=gangstar_archive_pool_take(archive);assert(t && ftell(t)==0);assert(!fclose(t));}
  assert(!gangstar_archive_pool_take(archive));
  assert(!fclose(b));
  assert(physical_opens==1);
 }
 int fd=gangstar_archive_open_shared(archive);assert(fd>=0 && physical_opens==1);
 assert(gangstar_archive_seek(fd,-4,SEEK_END)==2119380684);
 assert(gangstar_archive_seek(fd,-1,SEEK_SET)==-1 && errno==EINVAL);
 assert(!gangstar_archive_close(fd));unlink(path);free(memory);
 puts("Shared OBB: 96 independent readers, one physical open, no per-open fstat, cached OBB stat, unlocked reads with worker pieces <= 64 KiB and whole frame reads, concurrent seeks/reads, exposure, sibling close isolation and stream pool reuse passed");
}
