#ifndef GANGSTAR_TEXTURE_LOD_H
#define GANGSTAR_TEXTURE_LOD_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint32_t skip, output_size; unsigned char header[128]; } RioTextureLod;
static inline uint32_t rio_lod_u32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline void rio_lod_put(unsigned char *p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) p[i] = n >> (8 * i);
}
#ifndef GANGSTAR_TEXTURE_LOD_EDGE
#define GANGSTAR_TEXTURE_LOD_EDGE 1024
#endif
#if GANGSTAR_TEXTURE_LOD_EDGE == 512
#define RIO_LOD_SKIP 2621440u
#define RIO_LOD_LEVELS 10
#elif GANGSTAR_TEXTURE_LOD_EDGE == 1024
#define RIO_LOD_SKIP 2097152u
#define RIO_LOD_LEVELS 11
#else
#error Unsupported world texture edge
#endif
#define RIO_LOD_OUTPUT_SIZE (2796344u - RIO_LOD_SKIP)
#ifdef GANGSTAR_WORLD_TEXTURE_LOD
#include "gangstar_world_texture_manifest.h"
#define RIO_LOD_RAM_LIMIT (32 * 1024 * 1024)
#define RIO_LOD_SLOTS 384
#define RIO_LOD_FAMILIES RIO_WORLD_LIGHTMAP_FAMILIES
#else
#define RIO_LOD_RAM_LIMIT (12 * 1024 * 1024)
#define RIO_LOD_SLOTS 32
#define RIO_LOD_FAMILIES 2
#endif
static inline unsigned rio_lod_lightmap_members(unsigned family) {
#ifdef GANGSTAR_WORLD_TEXTURE_LOD
    return family<RIO_WORLD_LIGHTMAP_FAMILIES ? rio_world_lightmaps[family].members : 0;
#else
    return family<2 ? 15 : 0;
#endif
}
// Separate transactional preparation state for each declared lightmap family.
static inline int rio_lod_lightmap_family(const char *name) {
    if (!name || strnlen(name, 256) == 256) return -1;
    const char *base = strrchr(name, '/'); base = base ? base + 1 : name;
#ifdef GANGSTAR_WORLD_TEXTURE_LOD
    for (unsigned i=0;i<RIO_WORLD_LIGHTMAP_FAMILIES;++i) {
        size_t n=strlen(rio_world_lightmaps[i].prefix);
        if (!strncmp(base,rio_world_lightmaps[i].prefix,n) && base[n]>='0' && base[n]<='3' &&
            !strcmp(base+n+1,".tga") && (rio_world_lightmaps[i].members & (1u<<(base[n]-'0')))) return (int)i;
    }
#else
    const char *prefixes[] = {"copacabana_lightmap0", "southfavela_lightmap0"};
    for (unsigned i = 0; i < 2; ++i) {
        size_t n = strlen(prefixes[i]);
        if (!strncmp(base, prefixes[i], n) && base[n] >= '0' && base[n] <= '3' && !strcmp(base + n + 1, ".tga")) return i;
    }
#endif
    return -1;
}
static inline int rio_lod_lightmap_name(const char *name) { return rio_lod_lightmap_family(name) >= 0; }
static inline int rio_lod_car_name(const char *name) {
#ifdef GANGSTAR_CAR_TEXTURE_LOD
    if (!name || strnlen(name,256)==256) return 0;
    if (!strncmp(name,"./",2)) name+=2;
    else if (!strncmp(name,"_packetc/",9) || !strncmp(name,"_packEtc/",9)) name+=9;
    const char *names[]={"car_cops_texture_d.tga","car_cops_texture_d_alpha.tga",
        "car_cops_texture_damage_d.tga","car_cops_texture_damage_d_alpha.tga",
        "car_poor_texture_d.tga","car_poor_texture_d_alpha.tga",
        "car_poor_texture_damage_d.tga","car_poor_texture_damage_d_alpha.tga"};
    for(unsigned i=0;i<sizeof(names)/sizeof(*names);++i)
        if(!strcmp(name,names[i]))return 1;
#else
    (void)name;
#endif
    return 0;
}
static inline int rio_lod_pedestrian_name(const char *name) {
#if defined(GANGSTAR_PEDESTRIAN_TEXTURE_EDGE) && GANGSTAR_PEDESTRIAN_TEXTURE_EDGE > 0
    if (!name) return 0;
    if (!strncmp(name,"./",2)) name+=2;
    else if (!strncmp(name,"_packetc/",9) || !strncmp(name,"_packEtc/",9)) name+=9;
    return !strcmp(name,"char_pedestrians.tga");
#else
    (void)name; return 0;
#endif
}
static inline int rio_lod_name(const char *name) {
    if (!name || strnlen(name, 256) == 256) return 0;
    if (rio_lod_car_name(name)) return 1;
    if (rio_lod_pedestrian_name(name)) return 1;
    if (rio_lod_lightmap_name(name)) return 1;
    const char *base = strrchr(name, '/'); base = base ? base + 1 : name;
#ifdef GANGSTAR_WORLD_TEXTURE_LOD
    // The low-detail city (CLowResCitySceneManager, drawn past the high-detail
    // distance) renders untextured when its *_lowres* atlases are served
    // reduced (hardware, 25 Dec 2026: the far Sugar Loaf had no texture until
    // they were left out). They are only ~20 sources, so they keep the original path.
    if (strstr(base, "_lowres")) return 0;
    size_t first=0, count=sizeof(rio_world_texture_names)/sizeof(*rio_world_texture_names);
    while (count) {
        size_t half=count/2, middle=first+half;
        int comparison=strcmp(rio_world_texture_names[middle],base);
        if (comparison<0) { first=middle+1; count-=half+1; } else count=half;
    }
    return first<sizeof(rio_world_texture_names)/sizeof(*rio_world_texture_names) && !strcmp(rio_world_texture_names[first],base);
#else
    return !strcmp(base, "ground_copa_01.tga") ||
        !strcmp(base, "southfavela_merged_atlas_exported_atlas0.tga") ||
        !strcmp(base, "cityofgod_tile.tga") ||
        !strcmp(base, "safehouse_abandonned_building_00_merged_atlas0.tga") ||
        !strcmp(base, "safehouse_abandonned_building_00_merged_atlas0_alpha.tga") ||
        !strcmp(base, "ground_copa_00.tga") ||
        !strcmp(base, "ground_copa_01_spec.tga") ||
        !strcmp(base, "copacabana_merge_atlas_atlas0.tga") ||
        !strcmp(base, "copacabana_merge_atlas_atlas0_alpha.tga") ||
        !strcmp(base, "southfavela_merged_atlas_exported_atlas1.tga") ||
        !strcmp(base, "southfavela_merged_atlas_exported_atlas1_alpha.tga") ||
        !strcmp(base, "southfavela_merged_atlas_exported_atlas0_alpha.tga") ||
        !strcmp(base, "ground_00.tga") ||
        !strcmp(base, "copacabana_merge_atlas_atlas1.tga") ||
        !strcmp(base, "copacabana_merge_atlas_atlas1_alpha.tga") ||
        !strcmp(base, "cliff.tga") ||
        !strcmp(base, "cliff_alpha.tga") ||
        !strcmp(base, "clifftexture02.tga") ||
        !strcmp(base, "tree_generic_lod.tga") ||
        !strcmp(base, "tree_generic_lod_alpha.tga") ||
        !strcmp(base, "copacabana_merge_atlas_alpha_atlas2.tga") ||
        !strcmp(base, "copacabana_merge_atlas_alpha_atlas2_alpha.tga") ||
        !strcmp(base, "southfavela_merged_atlas_exported_alpha_atlas2.tga") ||
        !strcmp(base, "southfavela_merged_atlas_exported_alpha_atlas2_alpha.tga");
#endif
}
// Lightmap layout remains unchanged; reduce other declared world sources.
static inline int rio_lod_replace_source(const char *name) {
    return rio_lod_name(name) && !rio_lod_lightmap_name(name);
}
// Exact supported Rio DDS/ETC0 2D chain only. Retain existing compressed mips;
// no decoding, filtering, or recompression. Unknown layouts use original data.
static inline int rio_lod_plan_edge(const unsigned char *h, size_t size, RioTextureLod *out,unsigned edge) {
    if(edge!=64 && edge!=128 && edge!=256 && edge!=512 && edge!=1024)return 0;   // 64-256: streaming placeholders
    if (size < 128) return 0;
    unsigned source_width=rio_lod_u32(h+16), source_height=rio_lod_u32(h+12);
    unsigned source=source_width>source_height?source_width:source_height;
    unsigned levels=source==2048?12:11;
    int shape=(source_width==source_height && (source==1024 || source==2048)) ||
        (source_width==512 && source_height==1024) || (source_width==1024 && source_height==512);
    if (!shape || source<=edge) return 0;
    if (rio_lod_u32(h) != 0x20534444 || rio_lod_u32(h + 4) != 124 ||
        rio_lod_u32(h + 8) != 0x21007 || rio_lod_u32(h + 20) || rio_lod_u32(h + 24) ||
        rio_lod_u32(h + 28) != levels || rio_lod_u32(h + 76) != 32 ||
        rio_lod_u32(h + 80) != 4 || rio_lod_u32(h + 84) != 0x30435445 ||
        rio_lod_u32(h + 108) != 0x401008 || rio_lod_u32(h + 112) ||
        rio_lod_u32(h + 116) || rio_lod_u32(h + 120) || rio_lod_u32(h + 124)) return 0;
    for (unsigned i = 32; i < 76; i += 4) if (rio_lod_u32(h + i)) return 0;
    for (unsigned i = 88; i < 108; i += 4) if (rio_lod_u32(h + i)) return 0;
    uint32_t payload=0,keep=0,width=source_width,height=source_height,skipped_levels=0;
    for (unsigned level = 0; level < levels; ++level) {
        unsigned level_bytes=((width+3)/4)*((height+3)/4)*8;
        payload+=level_bytes;
        if (width<=edge && height<=edge) keep+=level_bytes;
        else ++skipped_levels;
        if(width>1) width>>=1;
        if(height>1) height>>=1;
    }
    if (size != 128 + payload) return 0;
    out->skip = payload - keep;
    out->output_size = size - out->skip;
    memcpy(out->header, h, 128);
    rio_lod_put(out->header+12,source_height>>skipped_levels);
    rio_lod_put(out->header+16,source_width>>skipped_levels);
    rio_lod_put(out->header+28,levels-skipped_levels);
    return 1;
}
static inline int rio_lod_plan(const unsigned char *h,size_t size,RioTextureLod *out) {
    return rio_lod_plan_edge(h,size,out,GANGSTAR_TEXTURE_LOD_EDGE);
}
static inline int rio_lod_plan_named(const unsigned char *h,size_t size,RioTextureLod *out,const char *name) {
#if defined(GANGSTAR_PEDESTRIAN_TEXTURE_EDGE) && GANGSTAR_PEDESTRIAN_TEXTURE_EDGE > 0
    if (rio_lod_pedestrian_name(name)) {
        if(size<128 || rio_lod_u32(h+12)!=2048 || rio_lod_u32(h+16)!=2048)return 0;
        return rio_lod_plan_edge(h,size,out,GANGSTAR_PEDESTRIAN_TEXTURE_EDGE);
    }
#endif
    if (rio_lod_car_name(name)) {
        // Only the observed full 2048 chain is changed; do not apply the world
        // 512 setting or shrink already-small variants of a matching filename.
        if(size<128 || rio_lod_u32(h+12)!=2048 || rio_lod_u32(h+16)!=2048)return 0;
        return rio_lod_plan_edge(h,size,out,1024);
    }
    return rio_lod_plan(h,size,out);
}
// Lightmaps retain every original byte and dimension; only their immutable
// source payload is eligible for the bounded, reclaimable CPU cache.
static inline int rio_lod_original_source(const char *name) {
    return rio_lod_lightmap_name(name);
}
// Fixed startup preload set (216 sources; the low-detail city atlases are left out). Other lightmaps remain eligible
// for demand caching without forcing all districts into memory at startup.
static inline int rio_lod_preload_source(const char *name) {
    if (rio_lod_car_name(name) || rio_lod_pedestrian_name(name)) return 0;
    if (rio_lod_replace_source(name)) return 1;
    if (!name) return 0;
    const char *base=strrchr(name,'/');base=base?base+1:name;
    return !strcmp(base,"rich_00_lightmap00.tga") ||
        !strcmp(base,"rich_01_lightmap00.tga") ||
        !strcmp(base,"sugarloaf_lightmap00.tga") ||
        !strcmp(base,"mountain_lightmap00.tga");
}
// Lightmaps that otherwise hitch on first use, in priority order. Loaded after the
// fixed startup set, using demand admission so they cannot displace that set.
static const char *const rio_lod_supplemental_sources[]={
    "downtown_00_lightmap00.tga", "downtown_01_lightmap00.tga",
    "middleclass_00_lightmap00.tga", "airport_lightmap00.tga"
};
static inline int rio_lod_cache_source(const char *name) {
    return rio_lod_replace_source(name) || rio_lod_original_source(name);
}
int gangstar_lightmap_read_range(uint32_t,void *,uint32_t,uint32_t);
int gangstar_texture_source_cached(uint32_t offset,uint32_t size);
int gangstar_texture_source_prepare(uint32_t offset,uint32_t size,const char *name);
const void *gangstar_texture_original_get(int, uint64_t, uint32_t, const char *, uint32_t *);
const void *gangstar_texture_lod_get(int, uint64_t, uint32_t, const char *, uint32_t *);
void gangstar_texture_lod_report(unsigned);
// Main-thread fixed preload phase; demand fills otherwise use spare capacity only.
void gangstar_texture_source_preloading(int);
#endif
