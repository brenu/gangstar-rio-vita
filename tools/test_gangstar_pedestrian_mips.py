"""Run the actual native atlas selector and VitaGL validation API with host mocks."""
from pathlib import Path
import subprocess

source = Path('source/gangstar_pedestrian_mips.c').read_text().replace('#include "utils/logger.h"', '#define l_warn(...) ((void)0)')
api = Path('lib/vitagl/source/textures.c').read_text()
api = api[api.index('int vglPedestrianNearMips('):api.index('\n#endif', api.index('int vglPedestrianNearMips('))]
code = r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
#define DATA_PATH "work/tests/near-mips-"
static unsigned selected_mode;
void vglPedestrianMipMode(unsigned mode,unsigned draws[2]){selected_mode=mode;draws[0]=draws[1]=0;}
#define TEXTURES_NUM 8
#define TEX_VALID 2
#define SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR 9
typedef struct {unsigned width,height;} SceGxmTexture;
typedef struct {unsigned status,mip_count,use_mips,lod_bias,mip_filter,format,rio_near_mip_bias;void *data;SceGxmTexture gxm_tex;} texture;
static texture texture_slots[TEXTURES_NUM];
static void vglGetTexSizes(const SceGxmTexture *t,unsigned *w,unsigned *h){*w=t->width;*h=t->height;}
''' + api + '\n' + source + r'''
int main(void) {
 texture *slot=&texture_slots[3];
 *slot=(texture){.status=TEX_VALID,.mip_count=10,.data=(void *)1,.format=9,.lod_bias=31,.gxm_tex={512,512}};
 unsigned state[4]={0};
 assert(!vglPedestrianNearMips(0,1,state) && !vglPedestrianNearMips(8,1,state));
 assert(!vglPedestrianNearMips(3,5,state));
 texture good=*slot;
 slot->mip_count=1;assert(!vglPedestrianNearMips(3,1,state));*slot=good;
 slot->data=0;assert(!vglPedestrianNearMips(3,1,state));*slot=good;
 slot->status=1;assert(!vglPedestrianNearMips(3,1,state));*slot=good;
 slot->format=8;assert(!vglPedestrianNearMips(3,1,state));*slot=good;
 slot->gxm_tex.width=256;assert(!vglPedestrianNearMips(3,1,state));*slot=good;
 unsigned char native[128]={0}; const char *name="_packEtc/char_pedestrians.tga";
 unsigned edge=512,id=3;memcpy(native+8,&name,sizeof(name));memcpy(native+0x18,&edge,4);memcpy(native+0x1c,&edge,4);memcpy(native+0x60,&id,4);
 gangstar_pedestrian_mips_uploaded(0);
 const char *excluded[]={"char_maincharacter.tga","car_poor_texture_d.tga","other/char_pedestrians.tga",NULL};
 for(unsigned i=0;i<4;++i){memcpy(native+8,&excluded[i],sizeof(name));gangstar_pedestrian_mips_uploaded((uintptr_t)native);assert(!slot->rio_near_mip_bias);}
 memcpy(native+8,&name,sizeof(name)); edge=256;memcpy(native+0x18,&edge,4);
 gangstar_pedestrian_mips_uploaded((uintptr_t)native);assert(!slot->rio_near_mip_bias);
 edge=512;memcpy(native+0x18,&edge,4);
 gangstar_pedestrian_mips_uploaded((uintptr_t)native);assert(slot->rio_near_mip_bias==1);
 slot->rio_near_mip_bias=0;assert(!memcmp(slot,&good,sizeof(good)));
 assert(vglPedestrianNearMips(3,1,state) && state[0]==10 && !state[1] && state[2]==31);
 remove(DATA_PATH "pedestrian-mips.mode");gangstar_pedestrian_mips_report();assert(selected_mode==1);
 FILE *f=fopen(DATA_PATH "pedestrian-mips.mode","wb");assert(f);fputs("256\n",f);fclose(f);
 gangstar_pedestrian_mips_report();assert(selected_mode==0);
 f=fopen(DATA_PATH "pedestrian-mips.mode","wb");assert(f);fputs("invalid\n",f);fclose(f);
 gangstar_pedestrian_mips_report();assert(selected_mode==0);
 f=fopen(DATA_PATH "pedestrian-mips.mode","wb");assert(f);fputs("hybrid\n",f);fclose(f);
 gangstar_pedestrian_mips_report();assert(selected_mode==1);remove(DATA_PATH "pedestrian-mips.mode");
}
'''
p = Path('work/tests/pedestrian_near_mips.c')
p.write_text(code)
subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable',
    '-fsanitize=address,undefined', '-DGANGSTAR_PEDESTRIAN_NEAR_MIPS', '-DGANGSTAR_PEDESTRIAN_TEXTURE_EDGE=512',
    '-Isource', str(p), '-o', 'work/tests/pedestrian_near_mips'], check=True)
subprocess.run(['work/tests/pedestrian_near_mips'], check=True)
print('Near mips: actual native atlas allowlist, 256 control exclusion, GL slot/dimensions/format/mips validation and unchanged native sampler passed')
