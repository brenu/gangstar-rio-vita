#ifndef RIO_COPY_AHEAD_H
#define RIO_COPY_AHEAD_H
#include <stdint.h>
#include <stddef.h>
#ifndef RIO_COPY_AHEAD
#define RIO_COPY_AHEAD 256 /* bytes: 8 cache lines of 32 bytes */
#endif
typedef uint8_t rio_copy16 __attribute__((vector_size(16),may_alias));
/* memcpy that asks for the next lines while it copies these. A prefetch past
 * the end is harmless. dst and src must have the same address modulo 16. */
static inline void rio_copy_ahead(uint8_t *dst,const uint8_t *src,size_t bytes) {
 while(bytes && ((uintptr_t)src&15u)) {*dst++=*src++;--bytes;}
 for(;bytes>=64;bytes-=64,src+=64,dst+=64) {
  __builtin_prefetch(src+RIO_COPY_AHEAD);__builtin_prefetch(src+RIO_COPY_AHEAD+32);
  const rio_copy16 *s=(const rio_copy16 *)src;rio_copy16 *d=(rio_copy16 *)dst;
  rio_copy16 a=s[0],b=s[1],c=s[2],e=s[3];
  d[0]=a;d[1]=b;d[2]=c;d[3]=e;
 }
 for(;bytes>=16;bytes-=16,src+=16,dst+=16)*(rio_copy16 *)dst=*(const rio_copy16 *)src;
 while(bytes--)*dst++=*src++;
}
#endif
