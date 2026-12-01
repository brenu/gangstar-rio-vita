#include "../source/gangstar_matrix.c"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
// The engine's mult34 (ELF 6a3928), written out in its own evaluation order.
static void engine_mult34(const float *A,const float *B,float *o) {
    for(int c=0;c<3;++c){const float *b=B+4*c;
        o[4*c+0]=(A[8]*b[2]+A[4]*b[1])+A[0]*b[0];
        o[4*c+1]=(A[1]*b[0]+A[5]*b[1])+A[9]*b[2];
        o[4*c+2]=(A[2]*b[0]+A[6]*b[1])+A[10]*b[2];
        o[4*c+3]=0.0f;}
    o[12]=((A[12]+B[12]*A[0])+A[4]*B[13])+A[8]*B[14];
    o[13]=((A[5]*B[13]+A[1]*B[12])+A[13])+A[9]*B[14];
    o[14]=((A[6]*B[13]+A[2]*B[12])+A[14])+A[10]*B[14];
    o[15]=1.0f;
}
static float rnd(void){return (float)rand()/RAND_MAX*200.0f-100.0f;}
int main(void){
    GangstarMatrix4 a,b,out;float ref[16];
    srand(7);
    for(int n=0;n<100000;++n){
        for(int i=0;i<16;++i){a.m[i]=rnd();b.m[i]=rnd();}
        a.identity=b.identity=0;out.identity=9;
        if(n%3==0){a.m[3]=INFINITY;a.m[7]=NAN;a.m[11]=-INFINITY;}
        assert(gangstar_matrix_mult34(&a,&b,&out)==&out);
        engine_mult34(a.m,b.m,ref);
        for(int i=0;i<16;++i){
            if((i&3)==3){assert(out.m[i]==ref[i]);continue;}
            int c=i/4,r=i%4;double bound=c==3?fabs(a.m[12+r]):0.0;
            for(int k=0;k<3;++k)bound+=fabs((double)a.m[4*k+r]*b.m[4*c+k]);
            assert(fabs((double)out.m[i]-ref[i])<=bound*4.0*0x1p-24);
        }
        assert(out.identity==0);
    }
    // Identity operands copy the other matrix and its flag.
    for(int i=0;i<16;++i){a.m[i]=rnd();b.m[i]=rnd();}
    a.identity=1;b.identity=0;memset(&out,0x55,sizeof(out));
    gangstar_matrix_mult34(&a,&b,&out);assert(!memcmp(&out,&b,65));
    a.identity=0;b.identity=1;
    gangstar_matrix_mult34(&a,&b,&out);assert(!memcmp(&out,&a,65));
    // Unaligned matrices (engine objects are only 4-byte aligned).
    unsigned char raw[3][80];GangstarMatrix4 *ua=(void *)(raw[0]+4),*ub=(void *)(raw[1]+4),*uo=(void *)(raw[2]+4);
    for(int i=0;i<16;++i){ua->m[i]=rnd();ub->m[i]=rnd();}
    ua->identity=ub->identity=0;gangstar_matrix_mult34(ua,ub,uo);engine_mult34(ua->m,ub->m,ref);
    for(int i=0;i<16;++i)assert(fabsf(uo->m[i]-ref[i])<=1e-2f);
    puts("Matrix mult34: engine order within rounding, w row, identity copies, non-finite w lanes and unaligned operands passed");
    return 0;
}
