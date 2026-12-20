#include "gangstar_memcpy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    unsigned char src[400], dst[400], ref[400];
    for (unsigned i = 0; i < sizeof(src); ++i) src[i] = (unsigned char)(i * 37u + 11u);
    unsigned checked = 0;
    for (size_t n = 0; n <= 300; ++n)
        for (unsigned so = 0; so < 16; ++so)
            for (unsigned dof = 0; dof < 16; ++dof) {
                memset(dst, 0xA5, sizeof(dst)); memset(ref, 0xA5, sizeof(ref));
                rio_small_copy(dst + dof, src + so, n);
                memcpy(ref + dof, src + so, n);
                assert(!memcmp(dst, ref, sizeof(dst)));   // copied bytes match, nothing else touched
                ++checked;
            }
    // A forward copy over an overlapping later destination region behaves like memmove for dst < src.
    unsigned char ov[64], ovref[64];
    for (unsigned i = 0; i < 64; ++i) ov[i] = ovref[i] = (unsigned char)i;
    rio_small_copy(ov, ov + 8, 40); memmove(ovref, ovref + 8, 40);
    assert(!memcmp(ov, ovref, 64));
    printf("Small memcpy: %u size/alignment cases match memcpy with no stray writes, threshold %u bytes\n", checked,
        RIO_SMALL_COPY_MAX);
    return 0;
}
