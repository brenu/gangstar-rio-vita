#include "../source/gangstar_udiv_vfp.c"
#include <assert.h>
#include <fenv.h>
#include <pthread.h>
#include <stdio.h>
static uint32_t ref(uint32_t n,uint32_t d) { return d?n/d:0xdeadbeef; }
static void check(uint32_t n,uint32_t d){
    uint32_t q=ref(n,d);assert(gangstar_udiv_vfp(n,d)==q);
    uint64_t pair=gangstar_udivmod_vfp(n,d);
    assert((uint32_t)pair==q && (uint32_t)(pair>>32)==n-q*d);
    if(d)assert((uint32_t)(pair>>32)<d);
}
static void *random_cases(void *arg) {
    uint32_t state=(uint32_t)(uintptr_t)arg;
    for(unsigned i=0;i<1000000;++i) {
        state=state*1664525u+1013904223u;uint32_t n=state;
        state=state*1664525u+1013904223u;uint32_t d=state|1;
        check(n,d);check(UINT32_MAX,d);check(n,(i&65535)+1);
    }
    return NULL;
}
int main(void) {
    original_unsigned_divide=ref;check(1,0);
    const int modes[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO};
    for(unsigned m=0;m<4;++m) {
        assert(!fesetround(modes[m]));
        for(uint32_t d=1;d<65536;++d) {
            check(0,d);check(d-1,d);check(d,d);check(d+1,d);check(UINT32_MAX,d);
            uint32_t q=UINT32_MAX/d;
            for(uint32_t k=q;k && k+8>=q;--k){uint32_t n=k*d;check(n,d);if(n)check(n-1,d);if(n<UINT32_MAX)check(n+1,d);}
        }
    }
    assert(!fesetround(FE_TONEAREST));
    pthread_t t[3];for(uintptr_t i=0;i<3;++i)assert(!pthread_create(t+i,NULL,random_cases,(void *)(i+7)));
    for(unsigned i=0;i<3;++i)assert(!pthread_join(t[i],NULL));
    puts("VFP quotient math: millions of integer boundaries/random operands, all rounding modes, concurrent callers, maximum integers and zero fallback passed");
}
