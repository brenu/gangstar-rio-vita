#include "../source/gangstar_texture_lod.c"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
static unsigned char dds[128];
static unsigned reads;
int __wrap_open(const char *p,int flags,...) { assert(strstr(p,"main.12030") && flags==O_RDONLY); return 99; }
int __wrap_fstat(int fd,struct stat *s) { assert(fd==99); memset(s,0,sizeof(*s));s->st_size=2119380688;return 0; }
void gangstar_archive_track(int fd,const char *p,int flags) { assert(fd==99 && strstr(p,".obb") && flags==O_RDONLY); }
ssize_t gangstar_archive_pread(int fd,void *out,size_t n,off_t off) {
    assert(fd==99 && off>=100);++reads;
    size_t at=(size_t)off-100;
    if(!at) { assert(n==128);memcpy(out,dds,n);return n; }
    assert(at>=128 && at+n<=2796344);
    if(n>4096)n=4096;
    for(size_t i=0;i<n;++i)((unsigned char *)out)[i]=(at+i)%251;
    return n;
}
int main(void) {
    const unsigned fields[]={0,4,8,12,16,28,76,80,84,108};
    const uint32_t values[]={0x20534444,124,0x21007,2048,2048,12,32,4,0x30435445,0x401008};
    for(unsigned i=0;i<10;++i)rio_lod_put(dds+fields[i],values[i]);
    const char *name="_packEtc/char_pedestrians.tga";
    assert(!rio_lod_pedestrian_name(NULL));
    assert(!rio_lod_pedestrian_name("other/char_pedestrians.tga"));
    assert(!rio_lod_pedestrian_name("char_pedestrians.tga.extra"));
    assert(!rio_lod_pedestrian_name("char_maincharacter.tga"));
    assert(!rio_lod_pedestrian_name("car_poor_texture_d.tga"));
    uint32_t size=0;
    const unsigned char *p=gangstar_texture_lod_get(0,100,2796344,name,&size);
#if defined(GANGSTAR_PEDESTRIAN_TEXTURE_EDGE) && GANGSTAR_PEDESTRIAN_TEXTURE_EDGE > 0
    const unsigned edge=GANGSTAR_PEDESTRIAN_TEXTURE_EDGE;
    const unsigned skip=edge==256?2752512:edge==512?2621440:2097152;
    assert(rio_lod_pedestrian_name(name) && rio_lod_pedestrian_name("./char_pedestrians.tga"));
    assert(rio_lod_name(name) && rio_lod_cache_source(name) && !rio_lod_preload_source(name));
    assert(p && size==2796344-skip);
    assert(rio_lod_u32(p+12)==edge && rio_lod_u32(p+16)==edge);
    for(size_t i=128;i<size;++i)assert(p[i]==(i+skip)%251);
    unsigned before=reads;
    uint32_t size2=0;
    const void *second=gangstar_texture_lod_get(0,100,2796344,name,&size2);
    assert(second && second!=p && size2==size && !memcmp(second,p,size) && reads==before);
    free((void *)p);free((void *)second);
    gangstar_texture_source_relieve(SIZE_MAX);
    dds[84]=0;
    assert(!gangstar_texture_lod_get(0,100,2796344,name,&size));
    dds[84]='E';
    RioTextureLod plan;
    rio_lod_put(dds+12,1024);rio_lod_put(dds+16,1024);rio_lod_put(dds+28,11);
    assert(!rio_lod_plan_named(dds,699192,&plan,name));
    printf("Pedestrian atlas %u: original compressed mips, owned cache copies, exact name and invalid-layout fallback passed\n",edge);
#else
    assert(!p && !reads && !rio_lod_name(name));
    puts("Pedestrian atlas flag off: original reader preserved");
#endif
}
