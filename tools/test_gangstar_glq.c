// GL worker queue: the same scripted GL frame, run directly and through the
// ring with a worker thread, must make identical calls and draws read identical
// bytes, although the "engine" overwrites its temporary memory after each call.
#define GLQ_HOST_TEST 1
#ifndef GLQ_RING_BYTES
#define GLQ_RING_BYTES 4096u
#endif
#include "../source/gangstar_glq.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

/* ---------------------------------------------------------------- fake GL */
static struct {
    GLuint array_buffer, element_buffer;
    struct { int enabled, size; GLenum type; GLsizei stride; const uint8_t *pointer; GLuint buffer; } attrib[GLQ_MAX_ATTRIBS];
    uint8_t buffers[8][512];
    uint64_t log[20000]; unsigned logged;
    pthread_t thread; int thread_seen;
} gl;
static void note(uint64_t v) { assert(gl.logged < 20000); gl.log[gl.logged++] = v; }
static uint64_t hash(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; while (n--) h = (h ^ *b++) * 1099511628211ull; return h; }
static void check_thread(void) {
    // vitaGL must never run on two threads at once: all calls come from one thread at a time.
    if (!gl.thread_seen) { gl.thread = pthread_self(); gl.thread_seen = 1; }
}
static unsigned type_size(GLenum t) { return type_bytes(t); }
static void f_bind_buffer(GLenum target, GLuint b) { check_thread(); if (target == GL_ARRAY_BUFFER) gl.array_buffer = b; else gl.element_buffer = b; note(0x100 + target * 16 + b); }
static void f_attrib_pointer(GLuint i, GLint size, GLenum type, GLboolean n, GLsizei stride, const void *p) {
    (void)n; gl.attrib[i].size = size; gl.attrib[i].type = type; gl.attrib[i].stride = stride;
    gl.attrib[i].buffer = gl.array_buffer; gl.attrib[i].pointer = gl.array_buffer ? gl.buffers[gl.array_buffer] + (uintptr_t)p : p;
}
// The game's view: these log; the replay helpers above set state silently.
static void g_attrib_pointer(GLuint i, GLint size, GLenum type, GLboolean n, GLsizei stride, const void *p) { f_attrib_pointer(i, size, type, n, stride, p); note(0x200 + i); }
static void g_enable(GLuint i) { gl.attrib[i].enabled = 1; note(0x300 + i); }
static void g_disable(GLuint i) { gl.attrib[i].enabled = 0; note(0x400 + i); }
static void g_uniform4fv(GLint loc, GLsizei count, const GLfloat *v) { note(hash(0x500 + loc, v, (size_t)count * 16)); }
static void g_matrix(GLint loc, GLsizei count, GLboolean t, const GLfloat *v) { note(hash(0x600 + loc + t, v, (size_t)count * 64)); }
static void g_uniform1i(GLint loc, GLint v) { note(0x700 + loc * 1000 + v); }
static void g_clear_color(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { float c[4] = {r, g, b, a}; note(hash(0x800, c, 16)); }
static void g_clear(GLbitfield m) { note(0x900 + m); }
static void g_buffer_sub(GLenum target, GLintptr offset, GLsizeiptr size, const void *data) {
    GLuint b = target == GL_ARRAY_BUFFER ? gl.array_buffer : gl.element_buffer;
    memcpy(gl.buffers[b] + offset, data, (size_t)size); note(hash(0xa00, data, (size_t)size));
}
static void g_vertex_attrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { float v[4] = {x, y, z, w}; note(hash(0xb00 + i, v, 16)); }
static uint64_t draw_reads(uint32_t vertex, uint64_t h) {
    for (unsigned a = 0; a < GLQ_MAX_ATTRIBS; ++a) if (gl.attrib[a].enabled) {
        unsigned element = gl.attrib[a].size * type_size(gl.attrib[a].type);
        unsigned stride = gl.attrib[a].stride ? (unsigned)gl.attrib[a].stride : element;
        h = hash(h, gl.attrib[a].pointer + (size_t)vertex * stride, element);
    }
    return h;
}
// A triangle list with a copy in GPU memory, and vertices that have settled.
static uint8_t settled_block[512]; static uint16_t city_list[6], gpu_list[6]; static unsigned lists_drawn, settled_drawn;
const uint16_t *glq_test_kept_list(const uint16_t *from, unsigned count, uint32_t *highest) {
    if (from != city_list) return NULL;
    assert(count == 6); memcpy(gpu_list, city_list, sizeof(gpu_list)); *highest = 21; return gpu_list;
}
int glq_test_settled(unsigned a, uintptr_t begin, uintptr_t end) {
    (void)a; const uintptr_t at = (uintptr_t)settled_block;
    if (begin < at || begin >= at + sizeof(settled_block)) return 0;
    assert(end <= at + sizeof(settled_block)); return 1;
}
static void g_draw_elements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    if (gangstar_glq_running()) {   // what vitaGL asks on the worker
        uint32_t highest; const uint16_t *list = gangstar_glq_replay_list(&highest);
        assert((list != NULL) == (indices == (const void *)city_list));
        if (list) { assert(highest == 21); indices = list; ++lists_drawn; }
        for (unsigned a = 0; a < GLQ_MAX_ATTRIBS; ++a) if (gl.attrib[a].enabled) {
            const int inside = gl.attrib[a].pointer >= settled_block && gl.attrib[a].pointer < settled_block + sizeof(settled_block);
            assert(gangstar_glq_replay_settled(a) == inside); settled_drawn += (unsigned)inside;
        }
    }
    const uint8_t *idx = gl.element_buffer ? gl.buffers[gl.element_buffer] + (uintptr_t)indices : indices;
    uint64_t h = 0xd00 + mode;
    for (GLsizei k = 0; k < count; ++k) {
        uint32_t v = type == GL_UNSIGNED_SHORT ? ((const uint16_t *)idx)[k] : type == GL_UNSIGNED_BYTE ? idx[k] : ((const uint32_t *)idx)[k];
        h = draw_reads(v, hash(h, &v, 4));
    }
    note(h);
}
static void g_draw_arrays(GLenum mode, GLint first, GLsizei count) {
    uint64_t h = 0xe00 + mode;
    for (GLsizei k = 0; k < count; ++k) h = draw_reads((uint32_t)(first + k), h);
    note(h);
}
static int swaps;
static void ordered(void *p) { note(0x1100 + *(unsigned *)p); free(p); }   // as the texture swaps: owns its argument
static void g_tex_parameter(GLenum t, GLenum n, GLint v) { note(0x1200 + t * 3 + n * 5 + (unsigned)v); }
// Textures and buffers: names are taken early, everything else keeps its order and contents.
static GLuint next_name = 1, names_seen[4096]; static unsigned names_count; static int fail_upload; static unsigned uploads_told;
static void g_gen(GLsizei n, GLuint *out) { for (GLsizei i = 0; i < n; ++i) out[i] = next_name++; }
static unsigned order_of(GLuint name) {   // the names differ between runs: log the order they were first used in
    for (unsigned i = 0; i < names_count; ++i) if (names_seen[i] == name) return i;
    names_seen[names_count] = name; return names_count++;
}
static void g_bind_texture(GLenum t, GLuint n) { note(0x1300 + t + (n ? 100000 + order_of(n) : 0)); }
static void g_active(GLenum u) { note(0x1400 + u); }
static void g_delete_textures(GLsizei n, const GLuint *names) { for (GLsizei i = 0; i < n; ++i) note(0x1500 + order_of(names[i])); }
static void g_compressed(GLenum t, GLint level, GLenum f, GLsizei w, GLsizei h, GLint b, GLsizei size, const void *d) { note(hash(0x1600 + t + level * 7 + f + w * 3 + h * 5 + b, d, (size_t)size)); }
static void g_image(GLenum t, GLint level, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum y, const void *d) { note(hash(0x1700 + t + level + i + w * 3 + h * 5 + b + f + y, d ? d : "", d ? (size_t)(w * h * 4) : 0)); }
static void g_part(GLenum t, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum k, const void *d) { note(hash(0x1800 + t + level + x * 3 + y * 5 + w * 7 + h * 11 + f + k, d, (size_t)(w * h * 2))); }
static void g_buffer_data(GLenum t, GLsizeiptr size, const void *d, GLenum u) { note(hash(0x1900 + t + u, d ? d : "", d ? (size_t)size : 0)); }
static void g_parameterf(GLenum t, GLenum n, GLfloat v) { note(hash(0x1a00 + t * 3 + n, &v, 4)); }
static void g_pixel_store(GLenum n, GLint v) { note(0x1b00 + n * 7 + (unsigned)v); }
static GLenum g_get_error(void) { if (fail_upload) { fail_upload = 0; return 0x505; } return 0; }
static uint64_t told_hash; static GLuint told_bound, deleted_early;
void glq_test_texture_uploaded(GLenum f, uint32_t bytes, const void *d, GLuint bound) { (void)f; ++uploads_told; told_hash = hash(1, d, bytes); told_bound = bound; }
void glq_test_texture_deleted(GLsizei n, const GLuint *names) { deleted_early = names[n - 1]; }
static void g_swap(void) { note(0xf00 + swaps++); }

/* -------------------------------------------- the engine's memory classes */
// A block whose release waits for the worker: drawn in place, never copied.
static uint8_t kept_block[1024]; static uint32_t kept_position; static unsigned kept_pins;
int glq_test_live(uintptr_t p) { return p >= (uintptr_t)kept_block && p < (uintptr_t)kept_block + sizeof(kept_block); }
void glq_test_pin(uintptr_t p, uint32_t position) { assert(glq_test_live(p)); kept_position = position; ++kept_pins; }
static void kept_reuse(void) {   // what the late release guarantees
    if (gangstar_glq_running() && (int32_t)(kept_position - gangstar_glq_consumed()) > 0) gangstar_glq_drain();   // as when the heap is full
}
static uint8_t heap_block[1024], *stack_lo, *stack_hi;
int glq_test_extra_range(uintptr_t p, uintptr_t *end) {
    if (p >= (uintptr_t)heap_block && p < (uintptr_t)heap_block + sizeof(heap_block)) { *end = (uintptr_t)heap_block + sizeof(heap_block); return 1; }
    if (glq_test_live(p)) { *end = (uintptr_t)kept_block + sizeof(kept_block); return 1; }
    if (gangstar_glq_owns(p, end)) return 1;
    return 0;
}
unsigned glq_test_scratch_ranges(uintptr_t *r, unsigned cap) {
    (void)cap; r[0] = 0x10; r[1] = 0x20; r[2] = (uintptr_t)stack_lo; r[3] = (uintptr_t)stack_hi; return 2;
}
void glq_test_bind_buffer(GLenum target, GLuint buffer) { if (target == GL_ARRAY_BUFFER) gl.array_buffer = buffer; else gl.element_buffer = buffer; }
void glq_test_attrib_pointer(GLuint i, GLint size, GLenum type, GLboolean n, GLsizei stride, const void *p) { f_attrib_pointer(i, size, type, n, stride, p); }

#define CALL(name, ...) ((void (*)())glq_test_recorder(#name))(__VA_ARGS__)
static uint8_t stable[2048];
static const uint8_t unchanging[64] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
// One "engine frame". After each call the engine reuses its temporary memory.
// The engine's stack is simulated by this frame's local array.
#pragma GCC diagnostic ignored "-Wdangling-pointer"
static void textures(unsigned round) {
    static GLuint kept[200]; static unsigned count; GLuint name[3] = {0}, buffer = 0; static uint8_t pixels[3000];
    if (!names_count) count = 0;
    for (unsigned i = 0; i < sizeof(pixels); ++i) pixels[i] = (uint8_t)(i * 11 + round);
    CALL(glGenTextures, 3, name); assert(name[0] && name[1] && name[2] && name[0] != name[1] && name[1] != name[2]);
    CALL(glActiveTexture, 0x84C0u + round % 8); CALL(glBindTexture, 0x0DE1u, name[0]);
    CALL(glCompressedTexImage2D, 0x0DE1u, 0, 0x8D64u, 64, 32, 0, 1024, pixels);
    const uint64_t sent = hash(1, pixels, 1024); memset(pixels, 0xee, 1024);
    if (gangstar_glq_running()) assert(told_hash == sent && told_bound == name[0]);
    CALL(glTexImage2D, 0x0DE1u, 1, 0x1908, 16, 8, 0, 0x1908u, 0x1401u, pixels + 1024); memset(pixels + 1024, 0xdd, 512);
    CALL(glTexImage2D, 0x0DE1u, 0, 0x1908, 16, 8, 0, 0x1908u, 0x1401u, NULL);
    CALL(glTexSubImage2D, 0x0DE1u, 0, 1, 2, 10, 5, 0x1907u, 0x8363u, pixels + 2000); memset(pixels + 2000, 0xcc, 100);
    {   // memory the engine deletes right after: read in place, deleted in order; and when it does not delete it after all
        uint8_t *memory = malloc(5000); for (unsigned i = 0; i < 5000; ++i) memory[i] = (uint8_t)(i * 5 + round);
        gangstar_glq_texture_leaving((uintptr_t)memory, 5000);
        CALL(glTexImage2D, 0x0DE1u, 0, 0x1908, 32, 32, 0, 0x1908u, 0x1401u, memory); CALL(glTexImage2D, 0x0DE1u, 1, 0x1908, 16, 14, 0, 0x1908u, 0x1401u, memory + 4096);
        if (round % 3 && !gangstar_glq_texture_delete((uintptr_t)memory, free)) { assert(!gangstar_glq_running()); free(memory); }
        gangstar_glq_texture_left();
        if (!(round % 3)) { memset(memory, 0xaa, 5000); free(memory); }
    }
    CALL(glTexParameterf, 0x0DE1u, 5u, 0.5f + (float)round);
    assert(((GLenum (*)(void))glq_test_recorder("glGetError"))() == 0);
    CALL(glPixelStorei, 0x0CF2u, 0);
    CALL(glGenBuffers, 1, &buffer); assert(buffer);
    CALL(glBufferData, GL_ARRAY_BUFFER, (GLsizeiptr)900, pixels + 2100, 0x88E4u); memset(pixels + 2100, 0xbb, 900);
    CALL(glBindTexture, 0x0DE1u, name[1]); CALL(glBindTexture, 0x0DE1u, name[2]);
    kept[count++] = name[1];
    CALL(glDeleteTextures, 1, name); if (gangstar_glq_running()) assert(deleted_early == name[0]);
    memset(name, 0xff, sizeof(name));
    if (round % 5 == 4) { CALL(glDeleteTextures, (GLsizei)count, kept); memset(kept, 0xff, sizeof(kept)); count = 0; }
}
static void frame(unsigned seed) {
    uint8_t stack_vertices[256];
    stack_lo = stack_vertices; stack_hi = stack_vertices + sizeof(stack_vertices);
    for (unsigned i = 0; i < sizeof(stable); ++i) stable[i] = (uint8_t)(i * 7 + seed);
    for (unsigned round = 0; round < 12; ++round) {
        for (unsigned i = 0; i < sizeof(heap_block); ++i) heap_block[i] = (uint8_t)(i * 13 + round + seed);
        for (unsigned i = 0; i < sizeof(stack_vertices); ++i) stack_vertices[i] = (uint8_t)(i * 3 + round);
        textures(round);
        CALL(glClearColor, 0.25f * round, 0.5f, 0.75f, 1.0f); CALL(glClear, 0x4100u);
        float uniform[8]; for (int i = 0; i < 8; ++i) uniform[i] = (float)(round * 10 + i);
        CALL(glUniform4fv, 3, 2, uniform); memset(uniform, 0x7f, sizeof(uniform));
        float matrix[16]; for (int i = 0; i < 16; ++i) matrix[i] = (float)(i + round);
        CALL(glUniformMatrix4fv, 5, 1, 0, matrix); memset(matrix, 0, sizeof(matrix));
        CALL(glUniform1i, 7, (int)round);
        CALL(glVertexAttrib4f, 2u, 1.0f, 2.0f, (float)round, 4.0f);
        // Stable client memory, VBO-free: drawn in place.
        CALL(glBindBuffer, GL_ARRAY_BUFFER, 0u);
        CALL(glEnableVertexAttribArray, 0u); CALL(glDisableVertexAttribArray, 1u);
        CALL(glVertexAttribPointer, 0u, 3, GL_FLOAT, 0, 16, stable);
        uint16_t indices[6] = {0, 1, 2, 2, 1, (uint16_t)(3 + round % 4)};
        CALL(glDrawElements, 4u, 6, GL_UNSIGNED_SHORT, indices); memset(indices, 0xff, sizeof(indices));
        // The engine reuses this "UI" array right after the draw (small draw: must be copied).
        for (unsigned i = 0; i < 128; ++i) stable[i] = (uint8_t)(i * 31 + round);
        // The city: settled vertices and a kept list. Nothing is copied, and the engine's list may change at once.
        if (!round) for (unsigned i = 0; i < sizeof(settled_block); ++i) settled_block[i] = (uint8_t)(i * 11 + 5);
        for (unsigned i = 0; i < 6; ++i) city_list[i] = (uint16_t)(i == 4 ? 21 : i * 2);
        uint64_t before_city = stats.copied_bytes;
        CALL(glVertexAttribPointer, 0u, 3, GL_FLOAT, 0, 20, settled_block + 8);
        CALL(glDrawElements, 4u, 6, GL_UNSIGNED_SHORT, city_list); memset(city_list, 0xee, sizeof(city_list));
        assert(stats.copied_bytes == before_city);
        // The same vertices next to an array the engine reuses: only that one is copied.
        for (unsigned i = 0; i < sizeof(stable); ++i) stable[i] = (uint8_t)(i * 29 + round);
        CALL(glEnableVertexAttribArray, 1u); CALL(glVertexAttribPointer, 1u, 2, GL_FLOAT, 0, 8, stable);
        uint16_t half[3] = {4, 0, 9};
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, half); memset(half, 0xff, sizeof(half)); memset(stable, 0x44, 80);
        assert(!gangstar_glq_running() || stats.copied_bytes == before_city + 80);
        // Temporary-heap stream (block), interleaved with a stable one.
        CALL(glEnableVertexAttribArray, 1u);
        CALL(glVertexAttribPointer, 0u, 2, GL_FLOAT, 0, 12, heap_block + 4);
        CALL(glVertexAttribPointer, 1u, 4, GL_UNSIGNED_BYTE, 1, 12, heap_block + 12);
        uint8_t small_indices[4] = {0, (uint8_t)(round % 9), 5, 7};
        CALL(glDrawElements, 5u, 4, GL_UNSIGNED_BYTE, small_indices);
        memset(heap_block, 0xaa, sizeof(heap_block)); memset(small_indices, 0, sizeof(small_indices));
        unsigned *owned = malloc(sizeof(*owned)); *owned = round;
        CALL(glTexParameteri, 1u, 2u, (int)round);
        gangstar_glq_call(ordered, owned);
        // A kept block, alone and mixed with a volatile one.
        kept_reuse();
        for (unsigned i = 0; i < sizeof(kept_block); ++i) kept_block[i] = (uint8_t)(i * 17 + round + seed);
        for (unsigned i = 0; i < sizeof(heap_block); ++i) heap_block[i] = (uint8_t)(i * 19 + round);
        uint64_t copied = stats.copied_bytes;
        CALL(glVertexAttribPointer, 0u, 2, GL_FLOAT, 0, 12, kept_block + 8);
        CALL(glVertexAttribPointer, 1u, 4, GL_UNSIGNED_BYTE, 1, 12, kept_block + 16);
        uint16_t kept_indices[3] = {(uint16_t)round, 40, 7};
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, kept_indices); memset(kept_indices, 0xff, sizeof(kept_indices));
        assert(stats.copied_bytes == copied);
        CALL(glVertexAttribPointer, 1u, 4, GL_UNSIGNED_BYTE, 1, 12, heap_block + 4);
        CALL(glDrawArrays, 5u, 2, 9);
        memset(heap_block, 0x77, sizeof(heap_block));
        // Stack stream with glDrawArrays from a non-zero first vertex.
        CALL(glDisableVertexAttribArray, 1u);
        CALL(glVertexAttribPointer, 0u, 2, GL_SHORT, 0, 8, stack_vertices);
        CALL(glDrawArrays, 6u, 3 + (int)(round % 3), 5);
        memset(stack_vertices, 0x55, sizeof(stack_vertices));
        // A VBO stream and VBO indices, updated with glBufferSubData.
        CALL(glBindBuffer, GL_ARRAY_BUFFER, 2u);
        uint8_t update[64]; for (int i = 0; i < 64; ++i) update[i] = (uint8_t)(i ^ round);
        CALL(glBufferSubData, GL_ARRAY_BUFFER, 32, 64, update); memset(update, 0, sizeof(update));
        CALL(glVertexAttribPointer, 0u, 4, GL_FLOAT, 0, 0, (const void *)16);
        CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, 3u);
        uint16_t vbo_indices[3] = {0, 1, (uint16_t)(round % 5)};
        CALL(glBufferSubData, GL_ELEMENT_ARRAY_BUFFER, 0, 6, vbo_indices);
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, (const void *)0);
        CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, 0u);
        // The heap stream again after the VBO bind: replay must not treat its
        // pointer as a buffer offset.
        CALL(glVertexAttribPointer, 1u, 2, GL_FLOAT, 0, 8, (const void *)0);
        CALL(glBindBuffer, GL_ARRAY_BUFFER, 0u);
        for (unsigned i = 0; i < sizeof(heap_block); ++i) heap_block[i] = (uint8_t)(i + round);
        CALL(glVertexAttribPointer, 0u, 2, GL_FLOAT, 0, 8, heap_block);
        CALL(glBindBuffer, GL_ARRAY_BUFFER, 2u);
        uint16_t mixed[3] = {1, 2, 3};
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, mixed);
        memset(heap_block, 0x11, sizeof(heap_block));
        CALL(glBindBuffer, GL_ARRAY_BUFFER, 0u);
        CALL(glDisableVertexAttribArray, 1u);
        // A stable client stream drawn through an index buffer: read in place,
        // as vitaGL does (the engine keeps it unchanged until presented).
        CALL(glVertexAttribPointer, 0u, 2, GL_SHORT, 0, 4, unchanging);
        CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, 3u);
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, (const void *)0);
        // A temporary-heap stream drawn through an index buffer: the whole
        // allocation is copied, then the engine reuses it at once.
        for (unsigned i = 0; i < sizeof(heap_block); ++i) heap_block[i] = (uint8_t)(i * 5 + round);
        CALL(glVertexAttribPointer, 0u, 2, GL_SHORT, 0, 4, heap_block + 64);
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, (const void *)0);
        memset(heap_block, 0x99, sizeof(heap_block));
        CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, 0u);
        CALL(glVertexAttribPointer, 0u, 2, GL_SHORT, 0, 4, unchanging);
        CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, 3u);
        CALL(glDrawElements, 4u, 3, GL_UNSIGNED_SHORT, (const void *)0);
        CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, 0u);
        memset(stack_vertices, 0x66, sizeof(stack_vertices));
        gangstar_glq_swap(g_swap);
    }
}

static void reset_gl(void) { memset(&gl, 0, sizeof(gl)); swaps = 0; names_count = 0; }
int main(void) {
    glq_test_settled_begin = (uintptr_t)settled_block; glq_test_settled_end = glq_test_settled_begin + sizeof(settled_block);
    glq_test_set_target("glBindBuffer", f_bind_buffer);
    glq_test_set_target("glVertexAttribPointer", g_attrib_pointer);
    glq_test_set_target("glEnableVertexAttribArray", g_enable);
    glq_test_set_target("glDisableVertexAttribArray", g_disable);
    glq_test_set_target("glUniform4fv", g_uniform4fv);
    glq_test_set_target("glUniformMatrix4fv", g_matrix);
    glq_test_set_target("glUniform1i", g_uniform1i);
    glq_test_set_target("glClearColor", g_clear_color);
    glq_test_set_target("glClear", g_clear);
    glq_test_set_target("glBufferSubData", g_buffer_sub);
    glq_test_set_target("glVertexAttrib4f", g_vertex_attrib4f);
    glq_test_set_target("glDrawElements", g_draw_elements);
    glq_test_set_target("glDrawArrays", g_draw_arrays);
    glq_test_set_target("glTexParameteri", g_tex_parameter);
    glq_test_set_target("glGenTextures", g_gen); glq_test_set_target("glGenBuffers", g_gen);
    glq_test_set_target("glBindTexture", g_bind_texture); glq_test_set_target("glActiveTexture", g_active);
    glq_test_set_target("glDeleteTextures", g_delete_textures); glq_test_set_target("glCompressedTexImage2D", g_compressed);
    glq_test_set_target("glTexImage2D", g_image); glq_test_set_target("glTexSubImage2D", g_part);
    glq_test_set_target("glBufferData", g_buffer_data); glq_test_set_target("glTexParameterf", g_parameterf);
    glq_test_set_target("glPixelStorei", g_pixel_store); glq_test_set_target("glGetError", g_get_error);

    reset_gl();
    for (unsigned s = 0; s < 3; ++s) frame(s);
    uint64_t direct[20000]; unsigned direct_count = gl.logged; memcpy(direct, gl.log, sizeof(direct));
    assert(direct_count > 300);

    static uint8_t storage[GLQ_RING_BYTES] __attribute__((aligned(64)));
    // Twice: from zero, and with the 32-bit byte counters wrapping mid-run.
    for (unsigned pass = 0; pass < 2; ++pass) {
    glq_test_origin = pass ? 0u - 8192u - 24u : 0; kept_position = glq_test_origin; kept_pins = 0;
    reset_gl();
    glq_test_start(storage);
    for (unsigned s = 0; s < 3; ++s) frame(s);
    glq_test_stop();
    assert(gl.logged == direct_count);
    for (unsigned i = 0; i < direct_count; ++i) {
        if (gl.log[i] != direct[i]) { printf("mismatch at call %u: %llx vs %llx\n", i, (unsigned long long)gl.log[i], (unsigned long long)direct[i]); return 1; }
    }
    assert(swaps == 36 && lists_drawn == 36 && settled_drawn == 72); lists_drawn = settled_drawn = 0;
    assert(kept_pins == 36 * 2);   // two streams of one block, then one
    if (pass) assert(gangstar_glq_consumed() < glq_test_origin);   // it did wrap
    }
    assert(glq_test_sync_draws() == 0);
    assert(uploads_told == 72 && !atomic_load(&uploads_waiting) && !atomic_load(&upload_errors) && lent.handed == 48 && lent.unexpected == 24);
    // A failed upload: the next ones run at once, so the engine is told itself.
    texture_names = (Names){0}; buffer_names = (Names){0}; reset_gl(); glq_test_start(storage);
    uint32_t some[64] = {0}; fail_upload = 1;
    CALL(glTexImage2D, 0x0DE1u, 0, 0x1908, 8, 8, 0, 0x1908u, 0x1401u, some); gangstar_glq_drain();
    assert(atomic_load(&upload_errors) == 1); fail_upload = 1;
    CALL(glTexImage2D, 0x0DE1u, 0, 0x1908, 8, 8, 0, 0x1908u, 0x1401u, some);
    assert(((GLenum (*)(void))glq_test_recorder("glGetError"))() == 0x505);
    glq_test_stop();
    printf("GL queue: %u calls replayed identically through a %u-byte ring (wraparound), volatile heap/stack/uniform/index data and reused small-draw arrays captured, VBO offsets kept, frame fence passed\n",
        direct_count, (unsigned)GLQ_RING_BYTES);
    return 0;
}
