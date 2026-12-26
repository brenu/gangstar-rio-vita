#include "../lib/vitagl/source/utils/near_mips.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    for (unsigned bias = 0; bias <= 4; ++bias)
    for (unsigned encoded = 0; encoded < 64; ++encoded)
    for (unsigned levels = 0; levels <= 17; ++levels) {
        uint32_t original[4] = {0x981135a5u | encoded << 21, 0x73498233, 0x12345678, 0xcafebabe};
        original[0] = (original[0] & ~UINT32_C(0x07e00000)) | encoded << 21;
        uint32_t saved[4], sampled[4]; memcpy(saved, original, 16);
        vgl_rio_near_mips(sampled, original, levels, bias);
        assert(!memcmp(original, saved, 16));
        assert(!memcmp(sampled+1, original+1, 12));
        if (!bias || levels < 2 || levels > 16) assert(!memcmp(sampled, original, 16));
        else {
            assert(((sampled[0] >> 21) & 63) == (encoded+bias > 63 ? 63 : encoded+bias));
            assert(((sampled[0] >> 17) & 15) == levels-1);
            assert(sampled[0] & 0x200);
            assert((sampled[0] & ~UINT32_C(0x07fe0200)) == (original[0] & ~UINT32_C(0x07fe0200)));
        }
    }
    for(unsigned levels=2;levels<=10;++levels) {
        uint32_t source[4]={UINT32_C(31)<<21 | (levels-1)<<17 | 0x1235,0xa41ff1ff,0x12340000,0x81000000},saved[4],sampled[4];
        memcpy(saved,source,16);
        vgl_rio_pedestrian_256(sampled,source,levels);
        assert(!memcmp(saved,source,16));
        assert(sampled[1]==0xa40ff0ff && sampled[2]==0x12360000 && sampled[3]==source[3]);
        assert(((sampled[0]>>17)&15)==levels-2);
        assert((sampled[0]&~UINT32_C(0x001e0000))==(source[0]&~UINT32_C(0x001e0000)));
        source[1]=0xa40ff0ff;vgl_rio_pedestrian_256(sampled,source,levels);assert(!memcmp(sampled,source,16));
    }
    puts("Near mips: draw-local descriptor, bias saturation, full mip chain, trilinear selection and unrelated state preservation passed");
}
