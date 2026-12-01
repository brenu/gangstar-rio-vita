// Host test for vitaGL's RAM shader cache (port): exact bytes, hash keys, bounds.
#define VGL_RAM_SHADER_ENTRIES 4
#define VGL_RAM_SHADER_BYTES 1000u
#include "utils/ram_shader_cache.h"
#include <assert.h>
#include <stdio.h>

static vgl_ram_shader_cache cache;
int main(void) {
	unsigned char a[300], b[300], c[500];
	for (unsigned i = 0; i < sizeof(a); i++) { a[i] = (unsigned char)i; b[i] = (unsigned char)(255 - i); }
	for (unsigned i = 0; i < sizeof(c); i++) c[i] = (unsigned char)(i * 7);
	size_t size = 0;
	assert(!vgl_ram_shader_find(&cache, 0x1111, &size) && cache.misses == 1);
	assert(vgl_ram_shader_store(&cache, 0x1111, a, sizeof(a)));
	a[0] = 99;                                   // the cache keeps its own copy
	const unsigned char *hit = vgl_ram_shader_find(&cache, 0x1111, &size);
	assert(hit && size == 300 && hit[0] == 0 && hit[299] == (unsigned char)299 && cache.hits == 1);
	assert(!vgl_ram_shader_store(&cache, 0x1111, b, sizeof(b)));            // same hash: first copy stays
	assert(((const unsigned char *)vgl_ram_shader_find(&cache, 0x1111, &size))[1] == 1);
	assert(vgl_ram_shader_store(&cache, 0x2222, b, sizeof(b)));
	assert(!vgl_ram_shader_store(&cache, 0x3333, c, sizeof(c)) && cache.refused == 1);   // byte limit
	hit = vgl_ram_shader_find(&cache, 0x2222, &size); assert(hit && size == 300 && hit[0] == 255);
	assert(vgl_ram_shader_store(&cache, 0x4444, c, 100) && vgl_ram_shader_store(&cache, 0x5555, c, 100));
	assert(!vgl_ram_shader_store(&cache, 0x6666, c, 10) && cache.refused == 2);          // entry limit
	assert(!vgl_ram_shader_store(&cache, 0x7777, NULL, 10) && !vgl_ram_shader_store(&cache, 0x7778, c, 0));
	assert(cache.count == 4 && cache.bytes == 800);
	puts("vitaGL RAM shader cache: exact copies, first-write wins per hash, byte and entry limits passed");
}
