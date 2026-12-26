/* Exact 32-bit unsigned quotient using the Cortex-A9's double divider.
 * Both integers are represented exactly in binary64. For n<2^32 and d!=0,
 * a nonintegral n/d is at least 1/d from an integer, whereas binary64's
 * rounding error is below (n/d)*2^-52 < 2^-20/d. Truncating the correctly
 * rounded result therefore gives the exact integer quotient. No estimates,
 * shared caches or approximation of the game's results are involved. */
#include <stdint.h>
static uint32_t (*original_unsigned_divide)(uint32_t,uint32_t);
#ifdef __vita__
__attribute__((naked,target("arm"))) uint32_t gangstar_udiv_vfp(uint32_t n,uint32_t d) {
    __asm__ volatile(
        "cmp r1, #0\n"
        "beq 1f\n"
        // Keep floating-point status/control identical to the integer helper.
        "vpush {d0-d1}\n"
        "vmrs r3, fpscr\n"
        "vmov s0, r0\n"
        "vmov s2, r1\n"
        "vcvt.f64.u32 d0, s0\n"
        "vcvt.f64.u32 d1, s2\n"
        "vdiv.f64 d0, d0, d1\n"
        "vcvt.u32.f64 s0, d0\n"
        "vmov r0, s0\n"
        "vmsr fpscr, r3\n"
        "vpop {d0-d1}\n"
        "bx lr\n"
        "1: ldr ip, =original_unsigned_divide\n"
        "ldr ip, [ip]\n"
        "bx ip\n"
        ".ltorg\n");
}
// __aeabi_uidivmod returns quotient in r0 and remainder in r1.
__attribute__((naked,target("arm"))) uint64_t gangstar_udivmod_vfp(uint32_t n,uint32_t d) {
    __asm__ volatile(
        "cmp r1, #0\n"
        "beq 1f\n"
        "vpush {d0-d1}\n"
        "vmrs ip, fpscr\n"
        "mov r2, r0\n"
        "mov r3, r1\n"
        "vmov s0, r0\n"
        "vmov s2, r1\n"
        "vcvt.f64.u32 d0, s0\n"
        "vcvt.f64.u32 d1, s2\n"
        "vdiv.f64 d0, d0, d1\n"
        "vcvt.u32.f64 s0, d0\n"
        "vmov r0, s0\n"
        "mls r1, r0, r3, r2\n"
        "vmsr fpscr, ip\n"
        "vpop {d0-d1}\n"
        "bx lr\n"
        // Retain the original zero-divisor behavior and remainder formula.
        "1: push {r0, r1, lr}\n"
        "ldr ip, =original_unsigned_divide\n"
        "ldr ip, [ip]\n"
        "blx ip\n"
        "pop {r1, r2, lr}\n"
        "mul r3, r2, r0\n"
        "sub r1, r1, r3\n"
        "bx lr\n"
        ".ltorg\n");
}
#else
uint32_t gangstar_udiv_vfp(uint32_t n,uint32_t d) {
    return d?(uint32_t)((double)n/(double)d):original_unsigned_divide(n,d);
}
uint64_t gangstar_udivmod_vfp(uint32_t n,uint32_t d) {
    uint32_t q=gangstar_udiv_vfp(n,d);
    return ((uint64_t)(n-q*d)<<32)|q;
}
#endif

#if defined(__vita__) && defined(GANGSTAR_UDIV_VFP)
#include "utils/logger.h"
#include <so_util/so_util.h>
#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>
extern so_module so_mod;
static uint32_t status(void) { uint32_t x;__asm__ volatile("vmrs %0, fpscr":"=r"(x));return x; }
__attribute__((naked,target("arm"))) static uint32_t register_check(uint32_t n,uint32_t d,uint64_t *registers) {
    __asm__ volatile(
        "push {r4, lr}\n"
        "vpush {d0-d1}\n"
        "mov r4, r2\n"
        "vldr d0, [r4]\n"
        "vldr d1, [r4, #8]\n"
        "bl gangstar_udiv_vfp\n"
        "vstr d0, [r4, #16]\n"
        "vstr d1, [r4, #24]\n"
        "vpop {d0-d1}\n"
        "pop {r4, pc}\n");
}
void gangstar_udiv_vfp_install(void) {
    uintptr_t address=so_symbol(&so_mod,"__aeabi_uidiv");
    const uint32_t expected[2]={0xe2512001,0x012fff1e};
    if(!address || memcmp((void *)address,expected,sizeof(expected))) {
        l_warn("RIO_UDIV_VFP unsupported helper; unchanged");return;
    }
    uintptr_t target=(so_mod.patch_head+3)&~(uintptr_t)3;
    const uint32_t code[4]={expected[0],expected[1],0xe51ff004,address+8};
    if(target+sizeof(code)>so_mod.patch_base+so_mod.patch_size)return;
    kuKernelCpuUnrestrictedMemcpy((void *)target,code,sizeof(code));kuKernelFlushCaches((void *)target,sizeof(code));
    original_unsigned_divide=(void *)target;
    uint64_t registers[4]={UINT64_C(0x0123456789abcdef),UINT64_C(0xfedcba9876543210),0,0};
    if(register_check(UINT32_MAX,97,registers)!=original_unsigned_divide(UINT32_MAX,97) ||
        registers[0]!=registers[2] || registers[1]!=registers[3]) {
        l_warn("RIO_UDIV_VFP register verification failed; unchanged");return;
    }
    uint32_t random=7;
    for(unsigned i=0;i<65536;++i) {
        random=random*1664525u+1013904223u;uint32_t n=random;
        random=random*1664525u+1013904223u;uint32_t d=(i&3)==0?(UINT32_C(1)<<(i%32)):random|1;
        uint32_t before=status(),actual=gangstar_udiv_vfp(n,d),after=status();
        if(before!=after || actual!=original_unsigned_divide(n,d) ||
            gangstar_udiv_vfp(UINT32_MAX,d)!=original_unsigned_divide(UINT32_MAX,d)) {
            l_warn("RIO_UDIV_VFP verification failed; unchanged");return;
        }
    }
    static const uint32_t divisors[]={31,97,193,389,769,1543,3079,6151};
    volatile uint32_t sum=0;
    uint64_t began=sceKernelGetProcessTimeWide();
    for(unsigned i=0;i<32768;++i)sum+=original_unsigned_divide(i*2654435761u,divisors[i&7]);
    unsigned old_us=(unsigned)(sceKernelGetProcessTimeWide()-began);
    began=sceKernelGetProcessTimeWide();
    for(unsigned i=0;i<32768;++i)sum+=gangstar_udiv_vfp(i*2654435761u,divisors[i&7]);
    unsigned fast_us=(unsigned)(sceKernelGetProcessTimeWide()-began);
    if(fast_us>=old_us) {
        l_warn("RIO_UDIV_VFP slower original_us=%u vfp_us=%u; unchanged",old_us,fast_us);return;
    }
    // The combined helper avoids the old helper's extra call and stack frame.
    uintptr_t mod_address=so_symbol(&so_mod,"__aeabi_uidivmod");
    int mod_ok=0;unsigned mod_old_us=0,mod_fast_us=0;
#ifdef GANGSTAR_UDIVMOD_VFP
    if(mod_address && *(const uint32_t *)mod_address==0xe92d4003) {
        uint32_t branch=0xeb000000u|((uint32_t)(((intptr_t)address-(intptr_t)(mod_address+12))/4)&0x00ffffffu);
        if(*(const uint32_t *)(mod_address+4)==branch) {
            uint64_t (*engine_mod)(uint32_t,uint32_t)=(void *)mod_address;
            mod_ok=1;
            for(unsigned i=0;i<32768;++i) {
                random=random*1664525u+1013904223u;uint32_t n=random;
                uint32_t d=(i&3)?divisors[i&7]:random|1;
                uint32_t before=status();uint64_t actual=gangstar_udivmod_vfp(n,d);uint32_t after=status();
                if(before!=after || actual!=engine_mod(n,d)){mod_ok=0;break;}
            }
            if(mod_ok) {
                began=sceKernelGetProcessTimeWide();
                for(unsigned i=0;i<32768;++i)sum+=(uint32_t)(engine_mod(i*2654435761u,divisors[i&7])>>32);
                mod_old_us=(unsigned)(sceKernelGetProcessTimeWide()-began);
                began=sceKernelGetProcessTimeWide();
                for(unsigned i=0;i<32768;++i)sum+=(uint32_t)(gangstar_udivmod_vfp(i*2654435761u,divisors[i&7])>>32);
                mod_fast_us=(unsigned)(sceKernelGetProcessTimeWide()-began);
                mod_ok=mod_fast_us<mod_old_us;
            }
        }
    }
#endif
    so_mod.patch_head=target+sizeof(code);hook_addr(address,(uintptr_t)gangstar_udiv_vfp);
    if(mod_ok)hook_addr(mod_address,(uintptr_t)gangstar_udivmod_vfp);
    l_warn("RIO_UDIV_VFP installed original_us=%u vfp_us=%u checksum=%u",old_us,fast_us,(unsigned)sum);
    l_warn("RIO_UDIVMOD_VFP installed=%d original_us=%u vfp_us=%u",mod_ok,mod_old_us,mod_fast_us);
}
#endif
