#include "gangstar_gpu_pools.h"
#include "gangstar_diagnostics.h"
#include "gangstar_render_sample.h"
/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2021      Rinnegatamante
 * Copyright (C) 2022-2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "utils/glutil.h"
#include "gangstar_asset_perf.h"
#include "gangstar_shader_warmup.h"

#include "utils/utils.h"
#include "utils/dialog.h"
#include "utils/logger.h"

#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <stdatomic.h>

// Helpers for our handling of shaders
GLboolean skip_next_compile = GL_FALSE;
char next_shader_fname[256];
void load_shader(GLuint shader, const char * string, size_t length);

void gl_preload() {
    if (!file_exists("ur0:/data/libshacccg.suprx")
        && !file_exists("ur0:/data/external/libshacccg.suprx")) {
        fatal_error("Error: libshacccg.suprx is not installed. "
                    "Google \"ShaRKBR33D\" for quick installation.");
    }

#ifdef USE_GLSL_SHADERS
    vglSetSemanticBindingMode(VGL_MODE_POSTPONED);
#endif
}

#ifdef GANGSTAR_SELECTIVE_VERTEX_COPY
#include "gangstar_vertex_scratch.h"
#include <so_util/so_util.h>
extern so_module so_mod;
// Supported ELF: CProcessBufferHeap::setSize stores begin/end at +0/+4;
// getProcessBufferHeapSize independently subtracts these same two fields.
unsigned gangstar_vertex_scratch_ranges(uintptr_t *ranges,unsigned capacity) {
 static uintptr_t (*get_heap)(void);
 static int resolved,reported_fallback;
 static uintptr_t reported[4];
 // The frame thread and the GL worker both classify vertex pointers; each
 // thread owns one stack cache, so neither evicts nor tears the other's.
 static struct {SceUID tid;uintptr_t lo,hi;} stacks[2]={{-1,0,0},{-1,0,0}};
 SceUID self=sceKernelGetThreadId();
 unsigned which=stacks[0].tid==self?0:stacks[1].tid==self?1:stacks[0].tid==-1?0:1;
 SceUID stack_tid=stacks[which].tid;uintptr_t stack_lo=stacks[which].lo,stack_hi=stacks[which].hi;
 if(capacity<2)return 0;
#ifdef GANGSTAR_GL_QUEUE
 /* The heap is per thread: the GL worker has none, and "unknown" would make
  * vitaGL copy every stream it draws, up to 5 MB a frame of streamed city. Its
  * draws come from the frame thread, so that thread's ranges are the answer. */
 static uintptr_t frame_ranges[4];
 static _Atomic int have_frame_ranges;
 extern int gangstar_glq_is_worker(void);
 if(gangstar_glq_is_worker()) {
  if(!atomic_load_explicit(&have_frame_ranges,memory_order_acquire))return 0;
  memcpy(ranges,frame_ranges,sizeof(frame_ranges));return 2;
 }
#endif
 if(!resolved) {
  resolved=1;
  uintptr_t address=so_symbol(&so_mod,"_ZN6glitch4core20getProcessBufferHeapEv");
  if(address && !(address&3)) {
   const uint32_t *code=(const uint32_t *)address;
   if(code[0]==0xe59f3010 && code[1]==0xe92d4010 && code[2]==0xe79f0003 && code[3]==0xebf484cf)
    get_heap=(void *)address;
  }
 }
 uintptr_t heap=get_heap?get_heap():0;
 if(heap && !(heap&3)) {
  const uintptr_t *bounds=(const uintptr_t *)heap;
  uintptr_t begin=bounds[0],end=bounds[1];
  SceUID tid=self;
  if(stack_tid!=tid) {
   SceKernelThreadInfo info={.size=sizeof(info)};
   if(sceKernelGetThreadInfo(tid,&info)>=0 && info.stack && info.stackSize>0 &&
      (uintptr_t)info.stack<=UINTPTR_MAX-(uintptr_t)info.stackSize) {
    stack_tid=tid;stack_lo=(uintptr_t)info.stack;stack_hi=stack_lo+(uintptr_t)info.stackSize;
   } else {stack_tid=-1;stack_lo=stack_hi=0;}
   stacks[which].lo=stack_lo;stacks[which].hi=stack_hi;stacks[which].tid=stack_tid;
  }
  if(begin && end>begin && end-begin<=64u*1024*1024 && !(begin&3) && !(end&3) && stack_hi>stack_lo) {
   ranges[0]=begin;ranges[1]=end;ranges[2]=stack_lo;ranges[3]=stack_hi;
#ifdef GANGSTAR_GL_QUEUE
   // The game can give the heap another size: the worker first finishes what it has.
   extern int gangstar_glq_is_frame_thread(void); extern void gangstar_glq_drain(void);
   if(gangstar_glq_is_frame_thread() && memcmp(frame_ranges,ranges,sizeof(frame_ranges))) {
    gangstar_glq_drain();
    memcpy(frame_ranges,ranges,sizeof(frame_ranges));atomic_store_explicit(&have_frame_ranges,1,memory_order_release);
   }
#endif
   if(memcmp(reported,ranges,sizeof(reported))) {
    memcpy(reported,ranges,sizeof(reported));
    l_info("RIO_VERTEX_SCRATCH begin=%p end=%p bytes=%u stack_begin=%p stack_end=%p",(void *)begin,(void *)end,(unsigned)(end-begin),(void *)stack_lo,(void *)stack_hi);
   }
   return 2;
  }
 }
 if(!reported_fallback) {reported_fallback=1;l_info("RIO_VERTEX_SCRATCH unavailable=1 fallback=copy_all");}
 return 0;
}

#endif

#ifdef GANGSTAR_GL_QUEUE
#include "gangstar_glq.h"
#endif
static int graphics_ready;

/* Called only at initialization; preserve exact placement evidence in quiet builds. */
void gangstar_vertex_pool_report(unsigned index,unsigned bytes,unsigned type,unsigned vram) {
    l_info("RIO_VERTEX_POOL index=%u bytes=%u memory_type=%u vram=%u",index,bytes,type,vram);
}

void gl_init() {
    if (graphics_ready) return;
    SceKernelFreeMemorySizeInfo before = {.size = sizeof(before)};
    sceKernelGetFreeMemorySize(&before);
    l_info("Before vitaGL: free user=%u CDRAM=%u physical=%u bytes",
            before.size_user, before.size_cdram, before.size_phycont);
    // vglInitExtended's RAM argument is a free-memory threshold, not a pool
    // budget. Use bounded pools alongside the shared libc/game heap.
    // In this pinned vitaGL revision the return value reports resolution
    // fallback, NOT initialization success (GL_FALSE is normal at 960x544).
    unsigned ram_mib=16,physical_mib=8;
#ifdef GANGSTAR_VERTEX_CPU_POOLS
    RioGpuPools pools=rio_gpu_pools(before.size_user,before.size_phycont);
    ram_mib=pools.ram_mib;physical_mib=pools.physical_mib;
    if(physical_mib<23)
        l_warn("RIO_GPU_POOLS reduced ram=%u physical=%u free_user=%u free_physical=%u",
            ram_mib,physical_mib,before.size_user,before.size_phycont);
#endif
    GLboolean fallback = vglInitWithCustomSizes(0, 960, 544,
        ram_mib * 1024 * 1024, 96 * 1024 * 1024, physical_mib * 1024 * 1024, 0, SCE_GXM_MULTISAMPLE_NONE);
    graphics_ready = 1;
#ifdef GANGSTAR_VITAGL_INDEX_COPY_MAX
    {
        extern int vglRioIndexCopySelfTest(void);
        if (!vglRioIndexCopySelfTest())
            fatal_error("vitaGL index copy self-test failed");
        l_info("RIO_INDEX_COPY self-test passed");
    }
#endif
#ifdef GANGSTAR_GL_QUEUE
    gangstar_glq_start();
#endif
#ifdef GANGSTAR_FRAME_CAP_30
    // Frame work is 25-40 ms in the city, so presenting on every vblank gives
    // an uneven mix of 16/33/50 ms frames that reads as stutter. Present every
    // second vblank instead for a steady 30 fps. (vglWaitVblankStart only
    // accepts on/off, so set the interval directly.)
    extern uint32_t vsync_interval;
    vsync_interval = 2;
#endif
    SceKernelFreeMemorySizeInfo after = {.size = sizeof(after)};
    sceKernelGetFreeMemorySize(&after);
    l_success("VitaGL init returned: resolution fallback=%d; pools RAM=%u CDRAM=96 physical=%u MiB",
              (int)fallback,ram_mib,physical_mib);
    l_info("After vitaGL: free user=%u CDRAM=%u physical=%u bytes",
            after.size_user, after.size_cdram, after.size_phycont);
}

#ifdef GANGSTAR_GL_QUEUE
static void gl_swap_buffers(void) { vglSwapBuffers(GL_FALSE); }
#endif
void gl_swap() {
#ifdef GANGSTAR_GL_QUEUE
    gangstar_glq_swap(gl_swap_buffers);
#ifdef GLQ_COMPARE
    gangstar_glq_compare_frame();
#endif
#else
    vglSwapBuffers(GL_FALSE);
#endif
#ifdef GANGSTAR_SELECTIVE_VERTEX_COPY
    gangstar_vertex_scratch_frame_end();
#endif
#ifdef GANGSTAR_STATIC_BUFFERS
    { void gangstar_static_buffers_frame_end(void); gangstar_static_buffers_frame_end(); }
#endif
#ifdef GANGSTAR_KEPT_LISTS
    { void gangstar_kept_lists_frame_end(void); gangstar_kept_lists_frame_end(); }
#endif
#ifdef GANGSTAR_OCCLUSION
    { void gangstar_occlusion_frame_end(void); gangstar_occlusion_frame_end(); }
#endif
#ifdef GANGSTAR_HIDDEN_CHECK
    { void gangstar_hidden_check_frame_end(void); gangstar_hidden_check_frame_end(); }
#endif
}

void gl_shutdown(void) {
    if (!graphics_ready) return;
    l_info("Graphics shutdown: waiting for GPU/display submissions");
#ifdef GANGSTAR_GL_QUEUE
    gangstar_glq_drain();
#endif
    glFinish();
    int result = sceGxmDisplayQueueFinish();
    l_info("Graphics shutdown: display queue drained result=0x%x", result);
    // This pinned vitaGL has no public context-destruction API. The process
    // teardown releases its pools; do not free buffers still owned by GXM.
    // Keep graphics_ready true: the context still exists until process exit,
    // including if a later stack-guard diagnostic needs to display a message.
}

void glShaderSource_soloader(GLuint shader, GLsizei count,
                             const GLchar **string, const GLint *_length) {
#ifdef DEBUG_OPENGL
    sceClibPrintf("[gl_dbg] glShaderSource<%p>(shader: %i, count: %i, string: %p, length: %p)\n", __builtin_return_address(0), shader, count, string, _length);
#endif
    if (!string) {
        l_error("<%p> Shader source string is NULL, count: %i",
                   __builtin_return_address(0), count);
        skip_next_compile = GL_TRUE;
        return;
    } else if (!*string) {
        l_error("<%p> Shader source *string is NULL, count: %i",
                   __builtin_return_address(0), count);
        skip_next_compile = GL_TRUE;
        return;
    }

    size_t total_length = 0;

    for (int i = 0; i < count; ++i) {
        total_length += (!_length || _length[i] < 0) ? strlen(string[i]) : (size_t)_length[i];
    }

    char * str = malloc(total_length+1);
    if (!str) fatal_error("Gangstar shader source allocation failed: %u bytes", (unsigned)total_length);
    size_t l = 0;

    for (int i = 0; i < count; ++i) {
        size_t part = (!_length || _length[i] < 0) ? strlen(string[i]) : (size_t)_length[i];
        memcpy(str + l, string[i], part);
        l += part;
    }
    str[total_length] = '\0';

#ifdef GANGSTAR_GRAPHICS_DIAGNOSTICS
    char *digest = str_sha1sum(str, total_length);
    if (digest) {
        char path[192];
        snprintf(path, sizeof(path), DATA_PATH "shader-diagnostics/%s.glsl", digest);
        if (!file_exists(path)) {
            sceIoMkdir(DATA_PATH "shader-diagnostics", 0777);
            file_save(path, (const uint8_t *)str, total_length);
        }
        GLint kind = 0;
        glGetShaderiv(shader, GL_SHADER_TYPE, &kind);
        l_info("Gangstar shader source: id=%u type=0x%x bytes=%u hash=%s", shader, kind, (unsigned)total_length, digest);
        free(digest);
    }
#endif
#ifdef GANGSTAR_REPEAT_CENSUS
    { void gangstar_skin_census_source(uint32_t, const char *, size_t); gangstar_skin_census_source(shader, str, total_length); }
#endif
#ifdef GANGSTAR_GPU_SKINNING
    {
#ifdef GANGSTAR_RELEASE_PERF_LOG
        uint32_t hash = 2166136261u;
        for (size_t i = 0; i < total_length; ++i) hash = (hash ^ (uint8_t)str[i]) * 16777619u;
        l_warn("RIO_SKIN_SOURCE shader=%u hash=0x%x", shader, (unsigned)hash);
#endif
        // Character shaders get Gameloft's GPU-skinning inputs so the engine skins on the GPU.
        char *gangstar_gpu_skin_patch(const char *, size_t, size_t *);
        size_t patched_length = 0;
        char *patched = gangstar_gpu_skin_patch(str, total_length, &patched_length);
        if (patched) {
            l_info("Gangstar GPU skinning: shader %u patched (%u -> %u bytes)", shader, (unsigned)total_length, (unsigned)patched_length);
            load_shader(shader, patched, patched_length);
            free(patched); free(str);
            return;
        }
    }
#endif
    load_shader(shader, str, total_length);

    free(str);
}

void glCompileShader_soloader(GLuint shader) {
#ifdef DEBUG_OPENGL
    sceClibPrintf("[gl_dbg] glCompileShader<%p>(shader: %i)\n", __builtin_return_address(0), shader);
#endif

#ifndef USE_GXP_SHADERS
    if (!skip_next_compile) {
        glCompileShader(shader);
        GLint compiled = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            char diagnostic[2048] = {0};
            glGetShaderInfoLog(shader, sizeof(diagnostic), NULL, diagnostic);
            l_error("Gangstar shader %u compilation failed: %s", shader, diagnostic);
        }
#ifdef DUMP_COMPILED_SHADERS
        void *bin = vglMalloc(32 * 1024);
        GLsizei len;
        vglGetShaderBinary(shader, 32 * 1024, &len, bin);
        file_save(next_shader_fname, bin, len);
        vglFree(bin);
#endif
    }
    skip_next_compile = GL_FALSE;
#endif
}

#if defined(USE_GLSL_SHADERS) && defined(DUMP_COMPILED_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char gxp_path[256];
    snprintf(gxp_path, sizeof(gxp_path), DATA_PATH"gxp/%s.gxp", sha_name);

    if (file_exists(gxp_path)) {
        uint8_t *buffer;
        size_t size;

        file_load(gxp_path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
        skip_next_compile = GL_TRUE;
    } else {
        glShaderSource(shader, 1, &string, &length);
        strcpy(next_shader_fname, gxp_path);
    }

    free(sha_name);
}
#elif defined(USE_GLSL_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    glShaderSource(shader, 1, &string, &length);
}
#elif defined(USE_CG_SHADERS) && defined(DUMP_COMPILED_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char gxp_path[256];
    char cg_path[256];
    snprintf(gxp_path, sizeof(gxp_path), DATA_PATH"gxp/%s.gxp", sha_name);
    snprintf(cg_path, sizeof(cg_path), DATA_PATH"cg/%s.cg", sha_name);

    if (file_exists(gxp_path)) {
        uint8_t *buffer;
        size_t size;

        file_load(gxp_path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
        skip_next_compile = GL_TRUE;
    } else if (file_exists(cg_path)) {
        char *buffer;
        size_t size;

        file_load(cg_path, (uint8_t **) &buffer, &size);

        glShaderSource(shader, 1, &string, &size);
        strcpy(next_shader_fname, gxp_path);

        free(buffer);
        skip_next_compile = GL_FALSE;
    } else {
        l_warn("Encountered an untranslated shader %s, saving GLSL "
               "and using a dummy shader.", sha_name);

        char glsl_path[256];
        snprintf(glsl_path, sizeof(glsl_path), DATA_PATH"glsl/%s.glsl", sha_name);
        file_mkpath(glsl_path, 0777);
        file_save(glsl_path, (const uint8_t *) string, length);

        if (strstr(string, "gl_FragColor")) {
            const char *dummy_shader = "float4 main() { return float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        } else {
            const char *dummy_shader = "void main(float4 out gl_Position : POSITION ) { gl_Position = float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        }

        skip_next_compile = GL_FALSE;
    }

    free(sha_name);
}
#elif defined(USE_CG_SHADERS) || defined(USE_GXP_SHADERS)
void load_shader(GLuint shader, const char * string, size_t length) {
    char* sha_name = str_sha1sum(string, length);

    char path[256];
#ifdef USE_CG_SHADERS
    snprintf(path, sizeof(path), DATA_PATH"cg/%s.cg", sha_name);
#else
    snprintf(path, sizeof(path), DATA_PATH"gxp/%s.gxp", sha_name);
#endif

    if (file_exists(path)) {
#ifdef USE_CG_SHADERS
        char *buffer;
        size_t size;

        file_load(path, (uint8_t **) &buffer, &size);

        glShaderSource(shader, 1, &string, &size);

        free(buffer);
#else
        uint8_t *buffer;
        size_t size;

        file_load(path, &buffer, &size);

        glShaderBinary(1, &shader, 0, buffer, (int32_t) size);

        free(buffer);
#endif
    } else {
        l_warn("Encountered an untranslated shader %s, saving GLSL "
               "and using a dummy shader.", sha_name);

        char glsl_path[256];
        snprintf(glsl_path, sizeof(glsl_path), DATA_PATH"glsl/%s.glsl", sha_name);
        file_mkpath(glsl_path, 0777);
        file_save(glsl_path, (const uint8_t *) string, length);

        if (strstr(string, "gl_FragColor")) {
            const char *dummy_shader = "float4 main() { return float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        } else {
            const char *dummy_shader = "void main(float4 out gl_Position : POSITION ) { gl_Position = float4(1.0,1.0,1.0,1.0); }";
            int32_t dummy_shader_len = (int32_t) strlen(dummy_shader);
            glShaderSource(shader, 1, &dummy_shader, &dummy_shader_len);
        }
    }

    free(sha_name);
}
#else
#error "Define one of (USE_GLSL_SHADERS, USE_CG_SHADERS, USE_GXP_SHADERS)"
#endif


void glLinkProgram_soloader(GLuint program) {
#if defined(GANGSTAR_GPU_SKINNING) && defined(GANGSTAR_RELEASE_PERF_LOG)
    GLuint attached[2]; GLsizei attached_count = 0;
    glGetAttachedShaders(program, 2, &attached_count, attached);
    for (GLsizei i = 0; i < attached_count; ++i) {
        GLint type = 0;
        glGetShaderiv(attached[i], GL_SHADER_TYPE, &type);
        if (type == GL_VERTEX_SHADER)
            l_warn("RIO_SKIN_LINK program=%u vertex=%u", program, attached[i]);
    }
#endif
    void *recipe = gangstar_shader_capture(program);
    uint64_t started = rio_diagnostic_clock();
    glLinkProgram(program);
    uint64_t elapsed = rio_diagnostic_clock() - started;
    gangstar_asset_sample(RIO_ASSET_SHADER, elapsed, 0);
    if (elapsed >= 20000)
        l_info("Gangstar shader link stall: program=%u elapsed_us=%u", program, (unsigned)elapsed);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    gangstar_shader_capture_finish(recipe, linked);
    if (!linked) {
        char diagnostic[2048] = {0};
        glGetProgramInfoLog(program, sizeof(diagnostic), NULL, diagnostic);
        l_error("Gangstar program %u link failed: %s", program, diagnostic);
        return;
    }
#ifdef GANGSTAR_REPEAT_CENSUS
    { void gangstar_skin_census_link(uint32_t); gangstar_skin_census_link(program); }
#endif
#ifdef GANGSTAR_GRAPHICS_DIAGNOSTICS
    GLint attributes = 0;
    glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &attributes);
    l_info("Gangstar program linked: id=%u attributes=%d", program, attributes);
    for (GLint i = 0; i < attributes && i < 16; ++i) {
        char name[128] = {0};
        GLint size = 0;
        GLenum type = 0;
        glGetActiveAttrib(program, i, sizeof(name), NULL, &size, &type, name);
        l_info("Gangstar attribute: program=%u location=%d type=0x%x size=%d name=%s",
            program, glGetAttribLocation(program, name), type, size, name);
    }
#endif
}

void glVertexAttribPointer_soloader(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer) {
    glVertexAttribPointer(index, size, type, normalized, stride, pointer);
#ifdef GANGSTAR_GRAPHICS_DIAGNOSTICS
    struct Format { GLuint index; GLint size; GLenum type; GLboolean normalized; GLsizei stride; };
    static struct Format formats[64];
    static unsigned count;
    for (unsigned i = 0; i < count; ++i) {
        struct Format *f = &formats[i];
        if (f->index == index && f->size == size && f->type == type && f->normalized == normalized && f->stride == stride) return;
    }
    if (count == 64) return;
    formats[count++] = (struct Format){index, size, type, normalized, stride};
    GLint buffer = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    l_info("Gangstar vertex format: index=%u size=%d type=0x%x normalized=%u stride=%d buffer=0x%x pointer=%p", index, size, type, normalized, stride, buffer, pointer);
#endif
}


// On-demand, one-frame evidence. Retain only observed API inputs, never change
// native uniforms or vertex data to manufacture an apparently correct HUD.
#if defined(GANGSTAR_REPEAT_CENSUS) && defined(GANGSTAR_GPU_SKINNING)
void gangstar_skin_uniform_location(GLuint, const char *, GLint);
void gangstar_skin_uniform_value(const char *, GLint, GLsizei, const GLfloat *, unsigned);
#define RIO_SKIN_LOCATION(p, n, l) gangstar_skin_uniform_location(p, n, l)
#define RIO_SKIN_VALUE(k, l, c, v, f) gangstar_skin_uniform_value(k, l, c, v, f)
#else
#define RIO_SKIN_LOCATION(p, n, l) ((void)0)
#define RIO_SKIN_VALUE(k, l, c, v, f) ((void)0)
#endif
void glUniform4f_soloader(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    const GLfloat value[4] = {x, y, z, w}; RIO_SKIN_VALUE("4f", location, 1, value, 4); (void)value;
    glUniform4f(location, x, y, z, w);
}
#if defined(GANGSTAR_GRAPHICS_DIAGNOSTICS) || defined(GANGSTAR_VERTEX_TRACE)
#include <so_util/so_util.h>
extern so_module so_mod;
#include "gangstar_vertex_watch.h"
static RioVertexWatch hud_vertex_watch;
#define HUD_UNIFORMS 2048
struct HudUniform { GLint location; GLuint program; char name[80]; GLfloat value[16]; int values, count, transpose, occupied; };
static struct HudUniform hud_uniforms[HUD_UNIFORMS];
static struct HudUniform *hud_uniform(GLint location, int create) {
    if (location == -1) return NULL;
    unsigned slot = ((unsigned)location * 2654435761u) % HUD_UNIFORMS;
    for (unsigned i = 0; i < HUD_UNIFORMS; ++i, slot = (slot + 1) % HUD_UNIFORMS) {
        struct HudUniform *entry = &hud_uniforms[slot];
        if (entry->occupied && entry->location == location) return entry;
        if (!entry->occupied) {
            if (!create) return NULL;
            entry->occupied = 1; entry->location = location; return entry;
        }
    }
    return NULL;
}
GLint glGetUniformLocation_soloader(GLuint program, const GLchar *name) {
    GLint location = glGetUniformLocation(program, name);
    RIO_SKIN_LOCATION(program, name, location);
    if (name && (strstr(name, "Matrix") || strstr(name, "matrix") || strstr(name, "scaleoffset") || strstr(name, "Sampler") || strstr(name, "texture") || strstr(name, "Color"))) {
        struct HudUniform *entry = hud_uniform(location, 1);
        if (entry) {
            entry->program = program;
            snprintf(entry->name, sizeof(entry->name), "%s", name);
            entry->values = 0;
        }
    }
    return location;
}
static FILE *hud_trace;
static void hud_values(GLint location, int count, int transpose, const GLfloat *value, int values) {
    // Value capture is on demand. Native uniform uploads must stay cheap
    // during ordinary gameplay, even if the diagnostic name table is full.
    if (!hud_trace) return;
    struct HudUniform *entry = hud_uniform(location, 0);
    if (entry && value && count > 0) {
        entry->count = count; entry->transpose = transpose; entry->values = values;
        memcpy(entry->value, value, values * sizeof(GLfloat));
    }
}
void glUniformMatrix4fv_soloader(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    RIO_SKIN_VALUE(transpose ? "matrix4fv-transposed" : "matrix4fv", location, count, value, 16);
    hud_values(location, count, transpose, value, 16);
    uint64_t began=gangstar_render_begin(RIO_RENDER_MATRIX,count>0?(unsigned)count:0);
    glUniformMatrix4fv(location, count, transpose, value);
    gangstar_render_end(RIO_RENDER_MATRIX,began);
}
void glUniform4fv_soloader(GLint location, GLsizei count, const GLfloat *value) {
    RIO_SKIN_VALUE("4fv", location, count, value, 4);
    hud_values(location, count, 0, value, 4);
    uint64_t began=gangstar_render_begin(RIO_RENDER_UNIFORM4,count>0?(unsigned)count:0);
    glUniform4fv(location, count, value);
    gangstar_render_end(RIO_RENDER_UNIFORM4,began);
}
void glUniform1i_soloader(GLint location, GLint value) {
    GLfloat input = value; hud_values(location, 1, 0, &input, 1);
    uint64_t began=gangstar_render_begin(RIO_RENDER_UNIFORM1,1);
    glUniform1i(location, value);
    gangstar_render_end(RIO_RENDER_UNIFORM1,began);
}
extern void vglDebugProgramState(GLuint program, void *output);
extern void vglSetDebugDrawOutput(void *output);
static unsigned hud_poll, hud_draws;
static GLuint hud_dumped[32];
static unsigned hud_dumped_count;
void gangstar_hud_trace_poll(void) {
    if (hud_trace) {
        SceKernelMemBlockInfo info={.size=sizeof(info)};
        int valid=hud_vertex_watch.begin &&
            sceKernelGetMemBlockInfoByAddr((void *)hud_vertex_watch.begin,&info)>=0 &&
            (uintptr_t)info.mappedBase==hud_vertex_watch.begin &&
            info.mappedSize==hud_vertex_watch.end-hud_vertex_watch.begin;
        rio_vertex_watch_report(&hud_vertex_watch,hud_trace,valid);
        fclose(hud_trace); hud_trace = NULL;
        FILE *done=fopen(DATA_PATH "hud-trace.done","wb");
        if(done){fprintf(done,"draws=%u\n",hud_draws);fclose(done);}
        l_info("Gangstar HUD trace completed: draws=%u", hud_draws);
        return;
    }
    if (++hud_poll % 60) return;
    FILE *request = fopen(DATA_PATH "hud-trace.request", "rb");
    if (!request) return;
    fclose(request); remove(DATA_PATH "hud-trace.request");
    hud_trace = fopen(DATA_PATH "hud-trace.log", "wb");
    hud_draws = 0; hud_dumped_count = 0;
    // Only re-read samples inside the persistent newlib heap, never freed
    // standalone memblocks or arbitrary GL pointers. Revalidate at frame end.
    hud_vertex_watch.begin=hud_vertex_watch.end=0;
    hud_vertex_watch.count=hud_vertex_watch.dropped=0;
    void *probe=malloc(1);SceKernelMemBlockInfo info={.size=sizeof(info)};
    if(probe && sceKernelGetMemBlockInfoByAddr(probe,&info)>=0 && info.mappedBase &&
       info.mappedSize<=UINTPTR_MAX-(uintptr_t)info.mappedBase) {
        hud_vertex_watch.begin=(uintptr_t)info.mappedBase;
        hud_vertex_watch.end=hud_vertex_watch.begin+info.mappedSize;
    }
    free(probe);
    sceIoMkdir(DATA_PATH "hud-textures", 0777);
}
static void hud_trace_draw(GLenum mode, GLint first, GLsizei count, GLenum index_type, const void *indices) {
    if (!hud_trace || hud_draws++ >= 256) return;
    GLint program = 0, framebuffer = 0, active = 0, elements = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &elements);
    fprintf(hud_trace, "draw=%u program=%d framebuffer=0x%x mode=0x%x count=%d first=%d index=0x%x ebo=0x%x\n", hud_draws, program, framebuffer, mode, count, first, index_type, elements);
    // Compare the engine's cached objects with actual GL bindings. Layout
    // verified against the supported ELF's CCommonGLDriver::setTexture.
    // E_TEXTURE_TYPE 1 is GL_TEXTURE_2D; category 0 is GL_TEXTURE_1D.
    static uintptr_t (*get_driver)(void);
    if (!get_driver) get_driver = (void *)so_symbol(&so_mod, "_Z14GetVideoDriverv");
    uintptr_t driver = get_driver ? get_driver() : 0;
    for (int unit = 0; unit < 8; ++unit) {
        GLint texture = 0; glActiveTexture(GL_TEXTURE0 + unit);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        fprintf(hud_trace, " tex%d=0x%x", unit, texture);
        if (driver) {
            uintptr_t object = *(uintptr_t *)(driver + 0x43c + unit * 4);
            fprintf(hud_trace, "[native=%p", (void *)object);
            if (object) fprintf(hud_trace, " gl=%u flags=%u size=%ux%u name=%s",
                *(unsigned *)(object + 0x60), *(unsigned char *)(object + 0x38),
                *(unsigned *)(object + 0x18), *(unsigned *)(object + 0x1c),
                *(const char **)(object + 8) ? *(const char **)(object + 8) : "(null)");
            fprintf(hud_trace, "]");
        }
        if (texture && program > 0) {
            SceGxmTexture *descriptor = vglGetGxmTexture(GL_TEXTURE_2D);
            fprintf(hud_trace, "(%ux%u format=0x%x type=0x%x data=%p)", sceGxmTextureGetWidth(descriptor), sceGxmTextureGetHeight(descriptor),
                sceGxmTextureGetFormat(descriptor), sceGxmTextureGetType(descriptor), vglGetTexDataPointer(GL_TEXTURE_2D));
            fprintf(hud_trace, "(min=%u mag=%u mipfilter=%u levels=%u lod=%u)", sceGxmTextureGetMinFilter(descriptor), sceGxmTextureGetMagFilter(descriptor),
                sceGxmTextureGetMipFilter(descriptor), sceGxmTextureGetMipmapCount(descriptor), sceGxmTextureGetLodBias(descriptor));
            if (
#ifndef GANGSTAR_VERTEX_TRACE
                1 &&
#else
                0 &&
#endif
                vglGetTexDataPointer(GL_TEXTURE_2D) && sceGxmTextureGetFormat(descriptor) == SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR && hud_dumped_count < 32) {
                unsigned seen = 0;
                for (unsigned k = 0; k < hud_dumped_count; ++k) if (hud_dumped[k] == (GLuint)texture) seen = 1;
                if (!seen) {
                    hud_dumped[hud_dumped_count++] = texture;
                    unsigned width = sceGxmTextureGetWidth(descriptor), height = sceGxmTextureGetHeight(descriptor);
                    char path[160]; snprintf(path, sizeof(path), DATA_PATH "hud-textures/tex-%u-%u-%u.etc1", texture, width, height);
                    FILE *output = fopen(path, "wb");
                    if (output) { fwrite(vglGetTexDataPointer(GL_TEXTURE_2D), 1, ((width+3)/4)*((height+3)/4)*8, output); fclose(output); }
                }
            }
        }
    }
    glActiveTexture(active); fprintf(hud_trace, "\n");
    for (unsigned i = 0; i < HUD_UNIFORMS; ++i) {
        struct HudUniform *entry = &hud_uniforms[i];
        if (!entry->occupied || entry->program != (GLuint)program) continue;
        fprintf(hud_trace, " uniform %s count=%d transpose=%d", entry->name, entry->count, entry->transpose);
        for (int j = 0; j < entry->values; ++j) fprintf(hud_trace, " %.7g", entry->value[j]);
        fprintf(hud_trace, "\n");
    }
    if (program <= 0) return;
    vglDebugProgramState(program, hud_trace);
    const char *names[] = {"Vertex", "Position", "TexCoord0", "texcoord0", "Texcoord0", "texcoord1", "TexCoord1", "Color0", "Color", "Normal", "Binormal", "Tangent"};
    for (unsigned n = 0; n < sizeof(names)/sizeof(names[0]); ++n) {
        GLint location = glGetAttribLocation(program, names[n]);
        if (location < 0) continue;
        GLint enabled = 0, buffer = 0, size = 0, stride = 0, type = 0;
        glGetVertexAttribiv(location, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled);
        if (!enabled) continue;
        glGetVertexAttribiv(location, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer);
        glGetVertexAttribiv(location, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
        glGetVertexAttribiv(location, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        glGetVertexAttribiv(location, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
        void *pointer = NULL; glGetVertexAttribPointerv(location, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
        fprintf(hud_trace, " attribute %s loc=%d buffer=0x%x size=%d stride=%d type=0x%x pointer=%p", names[n], location, buffer, size, stride, type, pointer);
        if (!buffer && pointer && size > 0 && size <= 4 && (type == GL_FLOAT || type == GL_SHORT || type == GL_UNSIGNED_BYTE) && (!index_type || !elements)) {
            int component = type == GL_FLOAT ? 4 : type == GL_SHORT ? 2 : 1;
            if (!stride) stride = size * component;
            for (int vertex = 0; vertex < 3 && vertex < count; ++vertex) {
                unsigned index = first + vertex;
                if (index_type && indices) {
                    if (index_type == GL_UNSIGNED_SHORT) index = ((const uint16_t *)indices)[vertex];
                    else if (index_type == GL_UNSIGNED_BYTE) index = ((const uint8_t *)indices)[vertex];
                    else if (index_type == GL_UNSIGNED_INT) index = ((const uint32_t *)indices)[vertex];
                    else break;
                }
                fprintf(hud_trace, " [%u:", index);
                const uint8_t *data = (const uint8_t *)pointer + index * stride;
                rio_vertex_watch_add(&hud_vertex_watch,names[n],hud_draws,index,data,(unsigned)(size*component));
                for (int j = 0; j < size; ++j) {
                    float value;
                    if (type == GL_FLOAT) memcpy(&value, data + j * 4, 4);
                    else if (type == GL_SHORT) { int16_t v; memcpy(&v, data + j * 2, 2); value = v; }
                    else value = data[j];
                    fprintf(hud_trace, " %.7g", value);
                }
                fprintf(hud_trace, "]");
            }
        }
        fprintf(hud_trace, "\n");
    }
}
void glDrawArrays_soloader(GLenum mode, GLint first, GLsizei count) {
    hud_trace_draw(mode, first, count, 0, NULL);
    uint64_t began=gangstar_render_begin(RIO_RENDER_ARRAYS,count>0?(unsigned)count:0);
    glDrawArrays(mode, first, count);
    gangstar_render_end(RIO_RENDER_ARRAYS,began);
}
void glDrawElements_soloader(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    hud_trace_draw(mode, 0, count, type, indices);
    GLint program = 0;
    if (hud_trace) glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    if (hud_trace && program > 0) vglSetDebugDrawOutput(hud_trace);
    uint64_t began=gangstar_render_begin(RIO_RENDER_ELEMENTS,count>0?(unsigned)count:0);
    glDrawElements(mode, count, type, indices);
    gangstar_render_end(RIO_RENDER_ELEMENTS,began);
    vglSetDebugDrawOutput(NULL);
}
#else
GLint glGetUniformLocation_soloader(GLuint program, const GLchar *name) {
    uint64_t began=gangstar_render_begin(RIO_RENDER_LOCATION,1);
    GLint result=glGetUniformLocation(program,name);gangstar_render_end(RIO_RENDER_LOCATION,began);
    RIO_SKIN_LOCATION(program, name, result);
    return result;
}
void glUniformMatrix4fv_soloader(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    RIO_SKIN_VALUE(transpose ? "matrix4fv-transposed" : "matrix4fv", location, count, value, 16);
    uint64_t began=gangstar_render_begin(RIO_RENDER_MATRIX,count>0?(unsigned)count:0);
    glUniformMatrix4fv(location, count, transpose, value);
    gangstar_render_end(RIO_RENDER_MATRIX,began);
}
void glUniform4fv_soloader(GLint location, GLsizei count, const GLfloat *value) {
    RIO_SKIN_VALUE("4fv", location, count, value, 4);
    uint64_t began=gangstar_render_begin(RIO_RENDER_UNIFORM4,count>0?(unsigned)count:0);
    glUniform4fv(location, count, value);
    gangstar_render_end(RIO_RENDER_UNIFORM4,began);
}
void glUniform1i_soloader(GLint location, GLint value) {
    uint64_t began=gangstar_render_begin(RIO_RENDER_UNIFORM1,1);
    glUniform1i(location, value);
    gangstar_render_end(RIO_RENDER_UNIFORM1,began);
}
void gangstar_hud_trace_poll(void) {}
void glDrawArrays_soloader(GLenum mode, GLint first, GLsizei count) {
    uint64_t began=gangstar_render_begin(RIO_RENDER_ARRAYS,count>0?(unsigned)count:0);
    glDrawArrays(mode, first, count);
    gangstar_render_end(RIO_RENDER_ARRAYS,began);
}
void glDrawElements_soloader(GLenum mode, GLsizei count, GLenum type, const void *indices) {
#ifdef GANGSTAR_REPEAT_CENSUS
    { void gangstar_skin_census_draw(void); gangstar_skin_census_draw(); }
#endif
    uint64_t began=gangstar_render_begin(RIO_RENDER_ELEMENTS,count>0?(unsigned)count:0);
#ifdef GANGSTAR_HIDDEN_CHECK
    int gangstar_hidden_check_begin(int); void gangstar_hidden_check_end(void);
    const int counted = gangstar_hidden_check_begin(count);
#endif
    glDrawElements(mode, count, type, indices);
#ifdef GANGSTAR_HIDDEN_CHECK
    if (counted) gangstar_hidden_check_end();
    if (counted == 2) {
        void gangstar_hidden_check_echo(void), vglRioVisWatchEnd(void);
        gangstar_hidden_check_echo(); glDrawElements(mode, count, type, indices); vglRioVisWatchEnd(); void vglRioClip(int, int, int, int); vglRioClip(0, 0, 0, 0);
    }
#endif
    gangstar_render_end(RIO_RENDER_ELEMENTS,began);
}
#endif

