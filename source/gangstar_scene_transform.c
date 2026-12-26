/* ISceneNode::getRelativeTransformation (ELF 697c70).
 * Build directly into the node's existing matrix: no returned temporary
 * matrix, 65-byte copy, or extra quaternion method call. Dirty flags, scale,
 * translation and operation order match the supported engine version. */
#include <stdint.h>
#include <string.h>
static float load_f(const unsigned char *p) { float f;memcpy(&f,p,4);return f; }
static void store_f(unsigned char *p,float f) { memcpy(p,&f,4); }
void *gangstar_scene_relative(void *object) {
    unsigned char *node=object,*m=node+84;
    uint32_t flags;memcpy(&flags,node+248,4);
    if (!(flags&0xe0)) return m;
    if (flags&0x60) {
        float x=load_f(node+164),y=load_f(node+168),z=load_f(node+172),w=load_f(node+176);
        float dx=x+x,dy=y+y,dz=z+z;
        float xx=dx*x,yy=dy*y,zz=dz*z,xy=dx*y,xz=dx*z,xw=dx*w,yz=dy*z,yw=dy*w,zw=dz*w;
        float values[16]={
            (1.0f-yy)-zz,xy+zw,xz-yw,0,
            xy-zw,(1.0f-xx)-zz,yz+xw,0,
            xz+yw,yz-xw,(1.0f-yy)-xx,0,
            0,0,0,1
        };
        float sx=load_f(node+180),sy=load_f(node+184),sz=load_f(node+188);
        if (sx!=1.0f || sy!=1.0f || sz!=1.0f)
            for(unsigned r=0;r<3;++r) { values[r]*=sx;values[r+4]*=sy;values[r+8]*=sz; }
        // Store only the matrix fields the original owns; preserve padding.
        memcpy(m,values,64);
    }
    m[64]=0;
    memcpy(m+48,node+152,12);
    flags&=~0xe0u;memcpy(node+248,&flags,4);
    return m;
}

#if defined(__vita__) && defined(GANGSTAR_SCENE_TRANSFORM)
#include "utils/logger.h"
#include <so_util/so_util.h>
#include <psp2/kernel/processmgr.h>
extern so_module so_mod;
void gangstar_scene_transform_install(void) {
    uintptr_t address=so_symbol(&so_mod,"_ZNK6glitch5scene10ISceneNode25getRelativeTransformationEv");
    const uint32_t expected[]={0xe92d4070,0xe59030f8,0xe24dd048,0xe1a04000};
    if (!address || memcmp((void *)address,expected,sizeof(expected))) {
        l_warn("RIO_SCENE_TRANSFORM unsupported layout; original retained");return;
    }
    void *(*engine)(void *)=(void *)address;
    static unsigned char fast[256] __attribute__((aligned(16))),slow[256] __attribute__((aligned(16)));
    uint32_t random=7;
    for(unsigned i=0;i<1024;++i) {
        memset(fast,0x5a,sizeof(fast));
        for(unsigned k=152;k<192;k+=4) {
            random=random*1664525u+1013904223u;
            store_f(fast+k,(float)(int32_t)random*0x1p-30f);
        }
        uint32_t flags=(i&7)*32u|0x81000108u;memcpy(fast+248,&flags,4);
        if(i&8)for(unsigned k=180;k<192;k+=4)store_f(fast+k,1.0f);
        memcpy(slow,fast,sizeof(fast));
        engine(slow);gangstar_scene_relative(fast);
        if(memcmp(fast,slow,sizeof(fast))) {
            l_warn("RIO_SCENE_TRANSFORM self-test failed sample=%u; original retained",i);return;
        }
    }
    uint32_t flags=0x160;
    for(unsigned k=152;k<192;k+=4)store_f(fast+k,0.25f);
    memcpy(slow,fast,sizeof(fast));
    uint64_t began=sceKernelGetProcessTimeWide();
    for(unsigned i=0;i<50000;++i){memcpy(slow+248,&flags,4);engine(slow);}
    unsigned original_us=(unsigned)(sceKernelGetProcessTimeWide()-began);
    began=sceKernelGetProcessTimeWide();
    for(unsigned i=0;i<50000;++i){memcpy(fast+248,&flags,4);gangstar_scene_relative(fast);}
    unsigned fast_us=(unsigned)(sceKernelGetProcessTimeWide()-began);
    if (memcmp(fast+84,slow+84,65))return;
    hook_addr(address,(uintptr_t)gangstar_scene_relative);
    l_warn("RIO_SCENE_TRANSFORM installed original_us=%u direct_us=%u",original_us,fast_us);
}
#endif
