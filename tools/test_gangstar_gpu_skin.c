// GPU-skinning shader rewrite. Game shader sources are proprietary and stay out
// of the repository; this test uses copies under work/ when present.
#include "../source/gangstar_gpu_skin.c"
#include <assert.h>
#include <stdio.h>
static char *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
    char *data = malloc((size_t)size + 1); fread(data, 1, (size_t)size, f); fclose(f);
    data[size] = 0; *n = (size_t)size; return data;
}
int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "work/hardware/prof-20261127-driving/shaders";
    const char *names[] = {"6567F60B4EBB.vert", "D6B3E9149CD5.vert", "0F428DE17C35.vert",
        "093816982E65.vert", "2EBC12BC929D.vert", "5111C69DF6F9.vert", "00797BFFA0E3.vert"};
    unsigned tested = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        char path[512]; snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        size_t n; char *src = load(path, &n);
        if (!src) continue;
        size_t out_n = 0; char *out = gangstar_gpu_skin_patch(src, n, &out_n);
        int recognised = i == 1;
#ifdef GANGSTAR_GPU_SKIN_LIT
        recognised |= i == 0 || i == 2 || i == 3;
#endif
        if (!recognised) { assert(!out); free(src); continue; }
        assert(out && out_n == strlen(out));
        // Declarations the engine looks for, before main.
        char *main_at = strstr(out, "void main()");
        if (!main_at) main_at = strstr(out, "void main(void)");
        assert(main_at && strstr(out, "uniform highp mat4 BoneMatrices[48];") < main_at);
        assert(strstr(out, "attribute mediump vec4 SkinWeights;") < main_at && strstr(out, "attribute mediump vec4 SkinIndices;") < main_at);
        // rio_skin reads the real attributes; the #defines come after it.
        assert(strstr(out, "void rio_skin()") < strstr(out, "#define Vertex rio_Vertex"));
        assert(strstr(out, "#define Normal rio_Normal") < main_at);
        // The skinning step is the first statement of main.
        char *brace = strchr(main_at, '{'); assert(brace && !strncmp(brace + 1, "\n    rio_skin();", 16));
        // The original text survives otherwise unchanged.
        char *original_main = strstr(src, "void main()");
        if (!original_main) original_main = strstr(src, "void main(void)");
        char *original_tail = strchr(original_main, '{') + 1;
        assert(!strcmp(brace + 1 + 16, original_tail));
        if (i == 1 || i == 5) assert(strstr(out, "#define Tangent rio_Tangent") && strstr(out, "#define Binormal rio_Binormal"));
        else assert(!strstr(out, "rio_Tangent"));
        // Unskinned draws (no skin attributes) keep the original vertex.
        assert(strstr(out, "if (SkinWeights.w == 1.0 && SkinIndices.w == 1.0"));
        assert(strstr(out, "bone = SkinIndices * WeightMask"));
        char dump[600]; snprintf(dump, sizeof(dump), "work/tests/skinned-%s", names[i]);
        FILE *f = fopen(dump, "wb"); if (f) { fwrite(out, 1, out_n, f); fclose(f); }
        free(out); free(src); ++tested;
    }
    // Any other source is left alone.
    size_t ignored; assert(!gangstar_gpu_skin_patch("void main() { }", 15, &ignored));
    printf("GPU skin rewrite: %u character shaders patched as expected%s; other shaders untouched\n",
        tested, tested ? "" : " (sources not present under work/, skipped)");
    return 0;
}
