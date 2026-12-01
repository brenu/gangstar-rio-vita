#include "../source/gangstar_vertex_xform.c"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
static float rnd(void){return (float)rand()/RAND_MAX*2000.0f-1000.0f;}
int main(void){
    srand(11);
    static unsigned char src[4096+3],fast[4096+3],slow[4096+3],inplace[4096+3];
    for(int round=0;round<2000;++round){
        float m[16];for(int i=0;i<16;++i)m[i]=rnd()*0.01f;
        unsigned sstride=12+4*(unsigned)(rand()%6),dstride=12+4*(unsigned)(rand()%6),count=1+(unsigned)(rand()%60);
        unsigned off=(unsigned)(rand()%4);   // byte-misaligned buffers
        for(unsigned i=0;i+4<=sizeof(src)-3;i+=4){float v=rnd();memcpy(src+off+i,&v,4);}
        memset(fast,0xAB,sizeof(fast));memset(slow,0xAB,sizeof(slow));
        gangstar_vertex_xform(src+off,sstride,fast+off,dstride,count,m);
        gangstar_vertex_xform_reference(src+off,sstride,slow+off,dstride,count,m);
        assert(!memcmp(fast,slow,sizeof(fast)));       // bit-identical, and nothing else written
        // In place (destination aliases source, same stride).
        memcpy(inplace,src,sizeof(src));
        float last_z;memcpy(&last_z,src+off+(count-1)*sstride+8,4);
        float returned=gangstar_vertex_xform(inplace+off,sstride,inplace+off,sstride,count,m);
        assert(!memcmp(&returned,&last_z,4));
        for(unsigned v=0;v<count;++v){
            float ref[3];gangstar_vertex_xform_reference(src+off+v*sstride,0,(unsigned char *)ref,0,1,m);
            assert(!memcmp(inplace+off+v*sstride,ref,12));
            assert(!memcmp(inplace+off+v*sstride+12,src+off+v*sstride+12,sstride-12));
        }
    }
    // Matches the engine's formula written out, ((c1*y + c0*x) + c3) + c2*z.
    float m[16];for(int i=0;i<16;++i)m[i]=(float)i*0.3f-2.0f;
    float v[3]={1.25f,-3.5f,7.75f},out[3];
    gangstar_vertex_xform((unsigned char *)v,12,(unsigned char *)out,12,1,m);
    for(int r=0;r<3;++r){volatile float t=m[4+r]*v[1];t=t+m[r]*v[0];t=t+m[12+r];t=t+m[8+r]*v[2];assert(out[r]==t);}
    assert(gangstar_vertex_xform((unsigned char *)v,12,(unsigned char *)out,12,0,m)==0.0f);
    puts("Vertex transform: bit-identical to the engine loop, strides, misaligned and in-place buffers, no extra writes, returned source z passed");
    return 0;
}
