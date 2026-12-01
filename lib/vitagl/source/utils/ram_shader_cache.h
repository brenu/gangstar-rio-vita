/* Port: RAM copy of vitaGL's on-card shader cache (HAVE_SHADER_CACHE).
 *
 * A cache hit used to cost sceIoOpen + 2x sceIoLseek + sceIoRead + sceIoClose
 * on ux0 for every shader. The engine rebuilds ~25 shaders at once about once
 * a minute (~66 ms in one frame on hardware, 29 Nov 2026), and those calls
 * queue behind other storage reads. Entries hold the exact cache-file bytes,
 * keyed by the same XXH3 source hash as the file name, so a RAM hit and a file
 * hit unserialize identically. Bounded by bytes and entries; full means the
 * file path is used as before. Callers serialize access (vitaGL's shader
 * functions run under THREAD_SAFE()). */
#ifndef VGL_RAM_SHADER_CACHE_H
#define VGL_RAM_SHADER_CACHE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef VGL_RAM_SHADER_ENTRIES
#define VGL_RAM_SHADER_ENTRIES 1024
#endif
#ifndef VGL_RAM_SHADER_BYTES
#define VGL_RAM_SHADER_BYTES (4u * 1024u * 1024u)
#endif

typedef struct { uint64_t hash; uint32_t size; void *data; } vgl_ram_shader;
typedef struct {
	vgl_ram_shader entries[VGL_RAM_SHADER_ENTRIES];
	unsigned count;
	size_t bytes;
	unsigned hits, misses, stored, refused;
} vgl_ram_shader_cache;

// Borrowed pointer to the cached bytes, or NULL.
static inline const void *vgl_ram_shader_find(vgl_ram_shader_cache *c, uint64_t hash, size_t *size) {
	for (unsigned i = 0; i < c->count; i++)
		if (c->entries[i].hash == hash) { *size = c->entries[i].size; c->hits++; return c->entries[i].data; }
	c->misses++;
	return NULL;
}

// Keeps a copy of `data` (the cache-file bytes). Returns 1 when stored.
static inline int vgl_ram_shader_store(vgl_ram_shader_cache *c, uint64_t hash, const void *data, size_t size) {
	if (!data || !size || size > UINT32_MAX) return 0;
	for (unsigned i = 0; i < c->count; i++) if (c->entries[i].hash == hash) return 0;
	if (c->count == VGL_RAM_SHADER_ENTRIES || size > VGL_RAM_SHADER_BYTES - c->bytes) { c->refused++; return 0; }
	void *copy = malloc(size);
	if (!copy) { c->refused++; return 0; }
	memcpy(copy, data, size);
	c->entries[c->count++] = (vgl_ram_shader){hash, (uint32_t)size, copy};
	c->bytes += size; c->stored++;
	return 1;
}
#endif
