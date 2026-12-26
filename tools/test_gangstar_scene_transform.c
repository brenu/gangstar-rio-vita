#include "../source/gangstar_scene_transform.c"
#include <assert.h>
#include <stdio.h>
static void reference(unsigned char *n) {
    uint32_t flags;memcpy(&flags,n+248,4);unsigned char *m=n+84;
    if(!(flags&0xe0))return;
    if(flags&0x60) {
        float x=load_f(n+164),y=load_f(n+168),z=load_f(n+172),w=load_f(n+176);
        volatile float dx=x+x,dy=y+y,dz=z+z;
        volatile float xx=dx*x,yy=dy*y,zz=dz*z,xy=dx*y,xz=dx*z,xw=dx*w,yz=dy*z,yw=dy*w,zw=dz*w;
        float q[16]={0};
        volatile float a=1.0f-yy,b=1.0f-xx;
        q[0]=a-zz;q[5]=b-zz;q[10]=a-xx;
        q[1]=xy+zw;q[4]=xy-zw;q[2]=xz-yw;q[8]=xz+yw;q[6]=yz+xw;q[9]=yz-xw;q[15]=1;
        memcpy(m,q,64);m[64]=0;
        float sx=load_f(n+180),sy=load_f(n+184),sz=load_f(n+188);
        if(sx!=1 || sy!=1 || sz!=1)for(unsigned r=0;r<3;++r){store_f(m+4*r,load_f(m+4*r)*sx);store_f(m+16+4*r,load_f(m+16+4*r)*sy);store_f(m+32+4*r,load_f(m+32+4*r)*sz);}
    }
    m[64]=0;memcpy(m+48,n+152,12);flags&=~0xe0u;memcpy(n+248,&flags,4);
}
int main(void) {
    uint32_t state=11;
    unsigned char raw[260],expected[260];
    for(unsigned i=0;i<100000;++i) {
        memset(raw,0x55,sizeof(raw));unsigned char *n=raw+(i&3);
        for(unsigned k=152;k<192;k+=4){state=state*1664525u+1013904223u;store_f(n+k,(float)(int32_t)state*0x1p-28f);}
        uint32_t flags=(i&7)*32u|0x81000108u;memcpy(n+248,&flags,4);
        if(i&8)for(unsigned k=180;k<192;k+=4)store_f(n+k,1.0f);
        memcpy(expected,raw,sizeof(raw));reference(expected+(i&3));
        assert(gangstar_scene_relative(n)==n+84 && !memcmp(raw,expected,sizeof(raw)));
    }
    puts("Scene local transforms: dirty and clean paths, rotation/scale/translation, original rounding, all flags, padding and unaligned nodes passed");
}
