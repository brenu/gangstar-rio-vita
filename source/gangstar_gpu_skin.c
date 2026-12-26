/* GPU skinning for character shaders (GANGSTAR_GPU_SKINNING).
 *
 * The engine asks every skinned material for a GPU-skinning technique
 * (CHardwareMatrixSkinTechnique::checkAvailabilityStatic): a shader with a
 * bone-matrix uniform (BoneMatrices) and SkinWeights/SkinIndices attributes.
 * The character shaders have neither, so all skinning runs on the CPU (~3.5%
 * of the frame thread). This adds Gameloft's own skinning inputs and math to
 * vertex shaders that skinned meshes draw with (identified on hardware),
 * matched by exact source fingerprint. The engine then chooses
 * its GPU-skinning path itself and uploads bones and weights.
 *
 * The lit shader is also used by a few unskinned meshes. Those draws have no
 * skin attributes; vitaGL feeds a disabled attribute as (0,0,0,1), so exactly
 * that value in both weights and indices selects the original vertex. A zero
 * first weight alone is not enough: a skinned vertex may carry its weight in a
 * later component.
 *
 * Meshes that also morph (near car bodies, faces) must stay on the CPU; see
 * gangstar_gpu_skin_batch.c. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int gangstar_gpu_skin_allowed = 1;   // cleared when a required engine guard is missing
typedef struct { uint32_t fnv; const char *const *skinned; } SkinShader;
// Attribute names each shader's skinned copy replaces (positions first).
#ifdef GANGSTAR_GPU_SKIN_LIT
static const char *const lit_attributes[] = {"Vertex", "Normal", NULL};
#endif
static const char *const character_attributes[] = {"Vertex", "Normal", "Binormal", "Tangent", NULL};
static const SkinShader shaders[] = {
#ifdef GANGSTAR_GPU_SKIN_LIT
    // Also drawn by unskinned meshes the engine batches (appendBatch); with skin attributes
    // declared, the batcher maps skin streams those meshes lack (IBuffer::map(null), 28 Nov 2026).
    {0xb34f8131u, lit_attributes},          // 6567F60B4EBB: Vertex/Normal/Color/texcoord0 lit shader
    {0xfa0cd5e8u, lit_attributes},          // 0F428DE17C35: alpha-test variant
    {0x3b1ac710u, lit_attributes},          // 093816982E65: alpha-blend variant
#endif
    // Vehicle variants 2fceb4b7, 12fc5d71 and 294dfc31 keep CPU skinning: near car
    // bodies vanish with them, even with the morph guard (hardware, 26 Dec 2026).
    {0x8ea385ceu, character_attributes},    // D6B3E9149CD5: normal-mapped character shader
};

static uint32_t fnv(const char *p, size_t n) {
    uint32_t h = 2166136261u;
    while (n--) { h ^= (uint8_t)*p++; h *= 16777619u; }
    return h;
}

static int append(char **out, size_t *used, size_t *cap, const char *text, size_t n) {
    if (*used + n + 1 > *cap) {
        size_t grown = (*cap + n + 1) * 2;
        char *bigger = realloc(*out, grown);
        if (!bigger) return 0;
        *out = bigger; *cap = grown;
    }
    memcpy(*out + *used, text, n); *used += n; (*out)[*used] = 0;
    return 1;
}
#define APPEND(s) append(&out, &used, &cap, (s), strlen(s))

// Returns a malloc'd skinned copy of source, or NULL when it is not one of the
// recognised character shaders (or anything about it is unexpected).
char *gangstar_gpu_skin_patch(const char *source, size_t bytes, size_t *patched_bytes) {
    if (!gangstar_gpu_skin_allowed || !source || bytes > (1u << 20)) return NULL;   // shader sources are a few KiB
    uint32_t h = fnv(source, bytes);
    const SkinShader *shader = NULL;
    for (unsigned i = 0; i < sizeof(shaders) / sizeof(*shaders); ++i) if (shaders[i].fnv == h) shader = &shaders[i];
    if (!shader) return NULL;
    // Insert before "void main", then call the skinning step first thing in main.
    const char *main_at = strstr(source, "void main()");
    if (!main_at) main_at = strstr(source, "void main(void)");
    if (!main_at) return NULL;
    const char *body = strchr(main_at, '{');
    if (!body || (size_t)(body + 1 - source) > bytes) return NULL;
    size_t prefix = (size_t)(main_at - source);
    if (prefix > bytes) return NULL;
    char *out = NULL; size_t used = 0, cap = 0;
    if (!append(&out, &used, &cap, source, prefix)) return NULL;
    APPEND("\n// --- GPU skinning (port, v3) ---\n"
           "uniform highp mat4 BoneMatrices[48];\n"
           "uniform lowp vec4 WeightMask;\n"
           "attribute mediump vec4 SkinWeights;\n"
           "attribute mediump vec4 SkinIndices;\n");
    for (const char *const *a = shader->skinned; *a; ++a) {
        char line[96];
        snprintf(line, sizeof(line), "%s rio_%s;\n", a == shader->skinned ? "highp vec4" : "highp vec3", *a);
        APPEND(line);
    }
    APPEND("void rio_skin()\n{\n"
           "    if (SkinWeights.w == 1.0 && SkinIndices.w == 1.0\n"
           "        && dot(SkinWeights.xyz, SkinWeights.xyz) == 0.0 && dot(SkinIndices.xyz, SkinIndices.xyz) == 0.0) {\n");
    for (const char *const *a = shader->skinned; *a; ++a) {
        char line[96]; snprintf(line, sizeof(line), "        rio_%s = %s;\n", *a, *a); APPEND(line);
    }
    APPEND("        return;\n    }\n"
           "    mediump vec4 w = SkinWeights * WeightMask;\n"
           // Components a mesh does not provide default to (0,0,0,1): an unused
           // index must not select a bone that was never uploaded.
           "    mediump vec4 bone = SkinIndices * WeightMask;\n"
           "    highp mat4 m = w.x * BoneMatrices[int(bone.x)]\n"
           "                 + w.y * BoneMatrices[int(bone.y)]\n"
           "                 + w.z * BoneMatrices[int(bone.z)]\n"
           "                 + w.w * BoneMatrices[int(bone.w)];\n");
    for (const char *const *a = shader->skinned; *a; ++a) {
        char line[128];
        if (a == shader->skinned) snprintf(line, sizeof(line), "    rio_%s = vec4((m * vec4(%s.xyz, 1.0)).xyz, 1.0);\n", *a, *a);
        else snprintf(line, sizeof(line), "    rio_%s = (m * vec4(%s, 0.0)).xyz;\n", *a, *a);
        APPEND(line);
    }
    APPEND("}\n");
    for (const char *const *a = shader->skinned; *a; ++a) {
        char line[96]; snprintf(line, sizeof(line), "#define %s rio_%s\n", *a, *a); APPEND(line);
    }
    APPEND("// --- end GPU skinning ---\n");
    if (!append(&out, &used, &cap, main_at, (size_t)(body + 1 - main_at))) { free(out); return NULL; }
    APPEND("\n    rio_skin();");
    if (!append(&out, &used, &cap, body + 1, bytes - (size_t)(body + 1 - source))) { free(out); return NULL; }
    *patched_bytes = used;
    return out;
}
