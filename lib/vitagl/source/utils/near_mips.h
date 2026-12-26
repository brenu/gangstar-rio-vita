#ifndef VGL_RIO_NEAR_MIPS_H
#define VGL_RIO_NEAR_MIPS_H
#include <stdint.h>
#include <string.h>
/* Draw-local descriptor: leave the shared texture and native sampler intact.
 * Positive bias delays use of the top level until larger projected texels.
 * GXM's bias is encoded with zero at 31. All original mip data stays resident. */
static inline void vgl_rio_near_mips(uint32_t out[4], const uint32_t in[4],
                                   unsigned levels, unsigned bias) {
    memcpy(out, in, 16);
    if (!bias || levels < 2 || levels > 16) return;
    unsigned encoded = (in[0] >> 21) & 63u;
    encoded = encoded + bias > 63u ? 63u : encoded + bias;
    out[0] = (in[0] & ~UINT32_C(0x07fe0200)) |
        (encoded << 21) | ((levels - 1) << 17) | UINT32_C(0x200);
}
/* Same resident pixels, but expose the 256 level as the base. The supported
 * 512-square ETC1 layout stores its first level in exactly 131072 bytes.
 * Preserve normalized UVs, filtering, wrapping, and the native LOD bias. */
static inline void vgl_rio_pedestrian_256(uint32_t out[4], const uint32_t in[4], unsigned levels) {
    memcpy(out,in,16);
    if (levels < 2 || levels > 16 || (in[1] & UINT32_C(0xe0ffffff)) != UINT32_C(0xa01ff1ff)) return;
    out[1] = (in[1] & UINT32_C(0xff000000)) | UINT32_C(0x000ff0ff);
    out[2] = in[2] + UINT32_C(131072);
    if (((in[0] >> 17) & 15u) != 15u)
        out[0] = (in[0] & ~UINT32_C(0x001e0000)) | ((levels-2) << 17);
}
#endif
