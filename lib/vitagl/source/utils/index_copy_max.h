#ifndef RIO_INDEX_COPY_MAX_H
#define RIO_INDEX_COPY_MAX_H
#include <stdint.h>
#include <stddef.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#ifndef RIO_INDEX_AHEAD
#define RIO_INDEX_AHEAD 128 /* indices: 8 cache lines of 32 bytes */
#endif
/* Copies 16-bit indices and returns the highest one, in a single pass. The
 * copy is byte-identical to memcpy and the result equals rio_index_max16. */
static inline uint32_t rio_index_copy_max16(uint16_t *dst,const uint16_t *src,size_t count) {
 size_t i=0;uint32_t hi=0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
 if(count>=16) {
  uint16x8_t m0=vdupq_n_u16(0),m1=vdupq_n_u16(0);
  for(;count-i>=16;i+=16) {
   /* The list is rarely in the cache, and this CPU does not fetch ahead by itself:
    * without this nearly all the time went into waiting for one line after another.
    * A prefetch past the end is harmless (it never faults). */
   __builtin_prefetch(src+i+RIO_INDEX_AHEAD);
   uint16x8_t a=vld1q_u16(src+i),b=vld1q_u16(src+i+8);
   vst1q_u16(dst+i,a);vst1q_u16(dst+i+8,b);
   m0=vmaxq_u16(m0,a);m1=vmaxq_u16(m1,b);
  }
  uint16x4_t m=vpmax_u16(vget_low_u16(vmaxq_u16(m0,m1)),vget_high_u16(vmaxq_u16(m0,m1)));
  m=vpmax_u16(m,m);m=vpmax_u16(m,m);
  hi=vget_lane_u16(m,0);
 }
#endif
 for(;i<count;++i){uint16_t v=src[i];dst[i]=v;if(v>hi)hi=v;}
 return hi;
}
#endif
