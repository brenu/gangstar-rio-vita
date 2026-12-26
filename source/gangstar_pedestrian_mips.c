#ifdef GANGSTAR_PEDESTRIAN_NEAR_MIPS
#include "gangstar_glq.h"
#include "gangstar_texture_lod.h"
#include "utils/logger.h"
#include <stdint.h>
#include <string.h>
#include <stdio.h>
extern int vglPedestrianNearMips(unsigned texture, unsigned bias, unsigned out[4]);
void gangstar_pedestrian_mips_uploaded(uintptr_t texture) {
    if (!texture) return;
    const char *name;
    memcpy(&name, (const void *)(texture + 8), sizeof(name));
    if (!name || strnlen(name, 192) == 192) return;
    unsigned width, height, gl_name;
    memcpy(&width, (const void *)(texture + 0x18), 4);
    memcpy(&height, (const void *)(texture + 0x1c), 4);
    memcpy(&gl_name, (const void *)(texture + 0x60), 4);
    static unsigned identity_reports;
    if (identity_reports < 4 || (strstr(name,"pedestrian") && identity_reports < 32)) {
        ++identity_reports;
        l_warn("RIO_PED_UPLOAD_ID native=%p gl_name=%u width=%u height=%u name=%s",
            (void *)texture,gl_name,width,height,name);
    }
    if (!rio_lod_pedestrian_name(name)) return;
    if (width != 512 || height != 512) return;
    unsigned state[4] = {0};
    GANGSTAR_GL_SYNC();
    int applied = vglPedestrianNearMips(gl_name, 1, state);
    static unsigned reports;
    if (reports++ < 16)
        l_warn("RIO_PED_NEAR_MIPS applied=%d gl_name=%u edge=512 bias=1 levels=%u native_use_mips=%u native_bias=%u native_mip_filter=%u selection=projected_size",
            applied, gl_name, state[0], state[1], state[2], state[3]);
}
/* Test control is read only at the existing five-second performance report.
 * It changes sampling of resident data, without a reload, movement or AI reset. */
void gangstar_pedestrian_mips_report(void) {
    extern void vglPedestrianMipMode(unsigned, unsigned[2]);
    static unsigned mode=1;
    FILE *f=fopen(DATA_PATH "pedestrian-mips.mode","rb");
    if(f) {
        char text[16]={0};size_t n=fread(text,1,sizeof(text),f);fclose(f);
        if(n==4 && !memcmp(text,"256\n",4))mode=0;
        if(n==7 && !memcmp(text,"hybrid\n",7))mode=1;
    }
    GANGSTAR_GL_SYNC();
    unsigned draws[2];vglPedestrianMipMode(mode,draws);
    l_warn("RIO_PED_MIP_MODE mode=%s previous_256_draws=%u previous_hybrid_draws=%u",
        mode?"hybrid":"256",draws[0],draws[1]);
}
#endif
