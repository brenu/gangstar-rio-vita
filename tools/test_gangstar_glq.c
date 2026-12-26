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
static void g_draw_elements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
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
static void g_swap(void) { note(0xf00 + swaps++); }

/* -------------------------------------------- the engine's memory classes */
// A block whose release waits for the worker: drawn in place, never copied.
static uint8_t kept_block[1024]; static uint32_t kept_position; static unsigned kept_pins;
int glq_test_live(uintptr_t p) { return p >= (uintptr_t)kept_block && p < (uintptr_t)kept_block + sizeof(kept_block); }
void glq_test_pin(uintptr_t p, uint32_t position) { assert(glq_test_live(p)); kept_position = position; ++kept_pins; }
static void kept_reuse(void) {   // what the late release guarantees
    while (gangstar_glq_running() && (int32_t)(kept_position - gangstar_glq_consumed()) > 0) usleep(5);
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
static void frame(unsigned seed) {
    uint8_t stack_vertices[256];
    stack_lo = stack_vertices; stack_hi = stack_vertices + sizeof(stack_vertices);
    for (unsigned i = 0; i < sizeof(stable); ++i) stable[i] = (uint8_t)(i * 7 + seed);
    for (unsigned round = 0; round < 12; ++round) {
        for (unsigned i = 0; i < sizeof(heap_block); ++i) heap_block[i] = (uint8_t)(i * 13 + round + seed);
        for (unsigned i = 0; i < sizeof(stack_vertices); ++i) stack_vertices[i] = (uint8_t)(i * 3 + round);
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

static void reset_gl(void) { memset(&gl, 0, sizeof(gl)); swaps = 0; }
int main(void) {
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
    assert(swaps == 36);
    assert(kept_pins == 36 * 3);   // two streams, then one
    if (pass) assert(gangstar_glq_consumed() < glq_test_origin);   // it did wrap
    }
    assert(glq_test_sync_draws() == 0);
    printf("GL queue: %u calls replayed identically through a %u-byte ring (wraparound), volatile heap/stack/uniform/index data and reused small-draw arrays captured, VBO offsets kept, frame fence passed\n",
        direct_count, (unsigned)GLQ_RING_BYTES);
    return 0;
}
