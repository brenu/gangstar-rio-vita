#include "../source/gangstar_morph_neon.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static float rnd(void){return (float)rand()/RAND_MAX*2000.0f-1000.0f;}
static uint32_t bits(float v){uint32_t b;memcpy(&b,&v,4);return b;}
int main(void){
    srand(19);
    enum{SIZE=8192+3};
    static unsigned char src[SIZE],fast[SIZE],slow[SIZE],inplace[SIZE],ref[SIZE];
    for(int round=0;round<3000;++round){
        unsigned sstride=12+4*(unsigned)(rand()%6),dstride=12+4*(unsigned)(rand()%6),count=(unsigned)(rand()%70);
        if(round%3==0){sstride=32;dstride=24;}            // the shape seen while driving
        unsigned off=(unsigned)(rand()%4);                 // byte-misaligned buffers
        uint32_t w=bits(rnd()*0.001f);
        for(unsigned i=0;i+4<=SIZE-3;i+=4){float v=rnd();memcpy(src+off+i,&v,4);v=rnd();memcpy(fast+off+i,&v,4);}
        memcpy(slow,fast,SIZE);
        // Blend into an existing output: bit-identical, nothing outside x, y, z written.
        gangstar_morph_add(fast+off,dstride,src+off,sstride,w,count);
        gangstar_morph_add_reference(slow+off,dstride,src+off,sstride,w,count);
        assert(!memcmp(fast,slow,SIZE));
        gangstar_morph_set(fast+off,dstride,src+off,sstride,w,count);
        gangstar_morph_set_reference(slow+off,dstride,src+off,sstride,w,count);
        assert(!memcmp(fast,slow,SIZE));
        gangstar_morph_copy(fast+off,dstride,src+off,sstride,count);
        for(unsigned v=0;v<count;++v)memcpy(slow+off+v*dstride,src+off+v*sstride,12);
        assert(!memcmp(fast,slow,SIZE));
        // In place (output aliases source, same stride).
        memcpy(inplace,src,SIZE);memcpy(ref,src,SIZE);
        gangstar_morph_add(inplace+off,sstride,inplace+off,sstride,w,count);
        gangstar_morph_add_reference(ref+off,sstride,ref+off,sstride,w,count);
        assert(!memcmp(inplace,ref,SIZE));
        memcpy(inplace,src,SIZE);memcpy(ref,src,SIZE);
        gangstar_morph_set(inplace+off,sstride,inplace+off,sstride,w,count);
        gangstar_morph_set_reference(ref+off,sstride,ref+off,sstride,w,count);
        assert(!memcmp(inplace,ref,SIZE));
    }
    // setWeightedVertex's branches, with the stride in the low half of the iterator's second word.
    static unsigned char a[64*32],out[64*24],expect[64*24];
    for(unsigned i=0;i<sizeof(a)/4;++i){float v=rnd();memcpy(a+i*4,&v,4);}
    memset(out,0x5a,sizeof(out));memcpy(expect,out,sizeof(out));
    gangstar_set_weighted_vertex(out,0xbeef0000u|24u,a,0x12340000u|32u,bits(0.0f),64);
    assert(!memcmp(out,expect,sizeof(out)));              // zero weight writes nothing
    gangstar_set_weighted_vertex(out,24,a,32,bits(-0.0f),64);
    assert(!memcmp(out,expect,sizeof(out)));              // -0 compares equal to 0, as vcmp does
    gangstar_set_weighted_vertex(out,0xbeef0000u|24u,a,32,bits(1.0f),64);
    for(unsigned v=0;v<64;++v)memcpy(expect+v*24,a+v*32,12);
    assert(!memcmp(out,expect,sizeof(out)));              // weight one copies x, y, z only
    gangstar_set_weighted_vertex(out,12,a,12,bits(1.0f),40);
    memcpy(expect,a,40*12);
    assert(!memcmp(out,expect,sizeof(out)));              // packed float3: one memcpy
    gangstar_set_weighted_vertex(out,24,a,32,bits(0.625f),64);
    gangstar_morph_set_reference(expect,24,a,32,bits(0.625f),64);
    assert(!memcmp(out,expect,sizeof(out)));
    puts("Morph blend: set/copy/add bit-identical to the engine loops, strides, misaligned and in-place buffers, no extra writes, setWeightedVertex branches passed");
    return 0;
}
