#include <stdint.h>
typedef struct { uint8_t b[512]; } Blob;
// Engine addresses are 32-bit offsets into this arena (0 stays null).
static Blob arena[8];
#define RIO_MATREUSE_BASE ((uintptr_t)arena)
#include "gangstar_material_reuse.h"
#include <assert.h>
#include <stdio.h>

static uint32_t addr(const void *p) { return p ? (uint32_t)((uintptr_t)p - (uintptr_t)arena) : 0; }
static void put32(Blob *x, unsigned o, uint32_t v) { memcpy(x->b + o, &v, 4); }
static void putp(Blob *x, unsigned o, const void *p) { put32(x, o, addr(p)); }

int main(void) {
    // arena[0] is never used, so no object sits at address 0.
    Blob *driverp = &arena[1], *materialp = &arena[2], *clonep = &arena[3], *rendererp = &arena[4], *bakerp = &arena[5],
         *otherp = &arena[6];
#define driver (*driverp)
#define material (*materialp)
#define clone (*clonep)
#define renderer (*rendererp)
#define baker (*bakerp)
#define other_renderer (*otherp)
    const unsigned pass = 3;
    put32(&renderer, 20, 64);               // 64-byte parameter block
    put32(&other_renderer, 20, 64);
    put32(&driver, 120, 2);                 // batching
    putp(&driver, 276, &baker);
    putp(&driver, 280, &clone);
    putp(&driver, 284, &material);
    driver.b[288] = pass; driver.b[236] = pass;
    putp(&material, 4, &renderer); putp(&clone, 4, &renderer);
    material.b[8] = clone.b[8] = 1; material.b[20] = clone.b[20] = 2;
    put32(&material, 16, 7); put32(&clone, 16, 7);
    for (unsigned i = 0; i < 64; ++i) material.b[40 + i] = clone.b[40 + i] = (uint8_t)(i * 5);
    put32(&material, 12, 1u << pass);       // dirty for this technique
    put32(&clone, 12, 0);                   // the clone's own dirty mask is not compared
    uint32_t d = addr(&driver), m = addr(&material);

    assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_EQUAL);
    // Only the 64-byte block counts: bytes past it may differ.
    clone.b[40 + 64] = 99;
    assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_EQUAL);
    // A changed parameter byte (first, last) makes the clone stale.
    clone.b[40] ^= 1; assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_DIFFERENT); clone.b[40] ^= 1;
    clone.b[103] ^= 1; assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_DIFFERENT); clone.b[103] ^= 1;
    // State bytes.
    clone.b[8] = 9; assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_DIFFERENT); clone.b[8] = 1;
    put32(&clone, 16, 8); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_DIFFERENT); put32(&clone, 16, 7);
    clone.b[20] = 0; assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_DIFFERENT); clone.b[20] = 2;
    // Clean and same last pass: the engine keeps the clone itself.
    put32(&material, 12, 0); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO);
    // Clean but last pass 0 (left by setMaterialInternal while batching): the engine would clone.
    driver.b[236] = 0; assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_EQUAL);
    assert(rio_material_reuse_check(d, m, pass, pass + 1) == RIO_MATREUSE_EQUAL);  // clean for its technique
    put32(&material, 12, 1u << pass);
    // Dirty with last pass 0: still reusable.
    assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_EQUAL);
    driver.b[236] = pass;
    // Dirty for a technique other than the pass: unsetting bit(pass) would not clean it.
    put32(&material, 12, 1u << (pass + 1));
    assert(rio_material_reuse_check(d, m, pass, pass + 1) == RIO_MATREUSE_NO);
    put32(&material, 12, 1u << pass);
    assert(rio_material_reuse_check(d, m, pass, pass + 1) == RIO_MATREUSE_NO);      // clean for its technique: kept
    assert(rio_material_reuse_check(d, m, pass + 1, pass + 1) == RIO_MATREUSE_NO);  // clone made for another pass
    put32(&driver, 120, 0); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO); put32(&driver, 120, 2);
    putp(&driver, 276, NULL); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO); putp(&driver, 276, &baker);
    putp(&driver, 280, NULL); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO); putp(&driver, 280, &clone);
    putp(&driver, 284, &clone); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO); putp(&driver, 284, &material);
    putp(&clone, 4, &other_renderer); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO); putp(&clone, 4, &renderer);
    put32(&renderer, 20, RIO_MATREUSE_MAX_BYTES + 1); assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_NO); put32(&renderer, 20, 64);
    assert(rio_material_reuse_check(0, m, pass, pass) == RIO_MATREUSE_NO);
    assert(rio_material_reuse_check(d, 0, pass, pass) == RIO_MATREUSE_NO);
    assert(rio_material_reuse_check(d, m, pass, pass) == RIO_MATREUSE_EQUAL);
    puts("gangstar_material_reuse: passed");
    return 0;
}
