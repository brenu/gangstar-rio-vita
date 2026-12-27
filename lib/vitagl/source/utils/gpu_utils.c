/*
 * This file is part of vitaGL
 * Copyright 2017, 2018, 2019, 2020 Rinnegatamante
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published
 * by the Free Software Foundation, version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

/* 
 * gpu_utils.c:
 * Utilities for GPU usage
 */

#include "../shared.h"

#include "texture_swizzler.h"
#include "etc1_mip_reserve.h"
#include "compressed_mip_layout.h"
#include "etc1_base_fallback.h"
#ifdef VGL_UPLOAD_STAGES
extern void gangstar_texture_alloc_failure(const void *,int,unsigned,unsigned,size_t) __attribute__((weak));
extern int gangstar_texture_fault_inject(const void *,int,unsigned,unsigned) __attribute__((weak));
extern void gangstar_texture_base_uploaded(const void *,const void *,unsigned,unsigned,unsigned) __attribute__((weak));
extern void gangstar_upload_layout_error(int,unsigned,unsigned,unsigned,unsigned) __attribute__((weak));
extern void gangstar_upload_fallback(unsigned,unsigned,unsigned,size_t,size_t,size_t,unsigned,size_t) __attribute__((weak));
extern uint64_t gangstar_upload_clock(void) __attribute__((weak));
extern void gangstar_upload_stage(unsigned, uint64_t, uint64_t) __attribute__((weak));
static inline uint64_t upload_clock(int enabled) {
    return enabled && gangstar_upload_clock && gangstar_upload_stage ? gangstar_upload_clock() : 0;
}
static inline void upload_stage(unsigned kind,uint64_t began,uint64_t bytes) {
    if (began) gangstar_upload_stage(kind,began,bytes);
}
#else
#define upload_clock(enabled) 0
#define upload_stage(kind,began,bytes) ((void)0)
#endif


#ifdef HAVE_TEX_CACHE
#define XXH_STATIC_LINKING_ONLY
#define XXH_NAMESPACE VITAGL_
#include "xxhash_utils.h"
#endif

#define STB_DXT_IMPLEMENTATION
#include "stb_dxt.h"

#ifdef HAVE_TEX_CACHE
uint32_t vgl_tex_cache_freq = 3600; // Number of frames prior a texture becomes cacheable if not used
#endif

#define vgl_alloc_attempt(alignment, size, type) \
	res = vgl_memalign(alignment, size, type); \
	if (res) \
		return res;

// VRAM usage setting
uint8_t use_vram_for_usse = GL_FALSE;

// Newlib mempool usage setting
GLboolean use_extra_mem = GL_TRUE;

static inline __attribute__((always_inline)) uint64_t morton_1(uint64_t x) {
	x = x & 0x5555555555555555;
	x = (x | (x >> 1)) & 0x3333333333333333;
	x = (x | (x >> 2)) & 0x0F0F0F0F0F0F0F0F;
	x = (x | (x >> 4)) & 0x00FF00FF00FF00FF;
	x = (x | (x >> 8)) & 0x0000FFFF0000FFFF;
	x = (x | (x >> 16)) & 0xFFFFFFFFFFFFFFFF;
	return x;
}

static inline __attribute__((always_inline)) void d2xy_morton(uint64_t d, uint64_t *x, uint64_t *y) {
	*x = morton_1(d);
	*y = morton_1(d >> 1);
}

static inline __attribute__((always_inline)) void extract_block(const uint8_t *src, int width, uint8_t *block) {
	for (int j = 0; j < 4; j++) {
		vgl_fast_memcpy(&block[j * 4 * 4], src, 16);
		src += width * 4;
	}
}

void dxt_compress(uint8_t *dst, uint8_t *src, int w, int h, int isdxt5) {
	uint8_t block[64];
	int s = MAX(w, h);
	uint32_t num_blocks = (s * s) / 16;
	uint64_t d, offs_x, offs_y;
	for (d = 0; d < num_blocks; d++) {
		d2xy_morton(d, &offs_x, &offs_y);
		if (offs_x * 4 >= h)
			continue;
		if (offs_y * 4 >= w)
			continue;
		extract_block(src + offs_y * 16 + offs_x * w * 16, w, block);
		stb_compress_dxt_block(dst, block, isdxt5, fast_texture_compression ? STB_DXT_NORMAL : STB_DXT_HIGHQUAL);
		dst += isdxt5 ? 16 : 8;
	}
}

static inline __attribute__((always_inline)) void *gpu_alloc_mapped_aligned_for_cpu_inner(size_t alignment, size_t size) {
	void *res;
	vgl_alloc_attempt(alignment, size, VGL_MEM_RAM)
	vgl_alloc_attempt(alignment, size, VGL_MEM_SLOW)
	vgl_alloc_attempt(alignment, size, VGL_MEM_BUDGET)
	vgl_alloc_attempt(alignment, size, VGL_MEM_VRAM)
	if (use_extra_mem) {
		res = vgl_memalign(alignment, size, VGL_MEM_EXTERNAL);
	}
	return res;
}

static inline __attribute__((always_inline)) void *gpu_alloc_mapped_aligned_for_gpu_inner(size_t alignment, size_t size) {
	void *res;
	vgl_alloc_attempt(alignment, size, VGL_MEM_VRAM)
	vgl_alloc_attempt(alignment, size, VGL_MEM_RAM)
	vgl_alloc_attempt(alignment, size, VGL_MEM_SLOW)
	vgl_alloc_attempt(alignment, size, VGL_MEM_BUDGET)
	if (use_extra_mem) {
		res = vgl_memalign(alignment, size, VGL_MEM_EXTERNAL);
	}
	return res;
}

#ifdef HAVE_TEX_CACHE
static inline __attribute__((always_inline)) uint32_t vgl_cache_old_textures(size_t size) {
	// Cache any unused texture to free enough space
	uint32_t cached_elements = 0;
	uint32_t cached_bytes = 0;
	while (vgl_uncached_tex_head && cached_bytes < size) {
		texture *tex = vgl_uncached_tex_head; // Just some readability sugar
		if ((tex->last_frame == OBJ_NOT_USED && tex->upload_frame != vgl_framecount) || (vgl_framecount - tex->last_frame > vgl_tex_cache_freq && tex->last_frame < OBJ_CACHED)) {
			if (tex->next)
				tex->next->prev = NULL;
			tex->last_frame = OBJ_CACHED;
			SceGxmTextureFormat tex_format = vglGetTexFormat(&tex->gxm_tex);
			uint8_t bpp = tex_format_to_bytespp(tex_format);
			uint32_t orig_w, orig_h;
			vglGetTexSizes(&tex->gxm_tex, &orig_w, &orig_h);
			uint32_t size = VGL_ALIGN(orig_w, 8) * bpp * orig_h;
			char fname[256], hash_str[24];
			uint64_t hash = XXH3_64bits(tex->data, size);
			sprintf(hash_str, "%llX", hash);
			sprintf(fname, "%s/%c%c", vgl_file_cache_path, hash_str[0], hash_str[1]);
			sceIoMkdir(fname, 0777);
			sprintf(fname, "%s/%c%c/%s.raw", vgl_file_cache_path, hash_str[0], hash_str[1], hash_str);
			SceUID f = sceIoOpen(fname, SCE_O_CREAT | SCE_O_TRUNC | SCE_O_WRONLY, 0777);
			sceIoWrite(f, tex->data, size);
			sceIoClose(f);
			vgl_free(tex->data);
			tex->hash = hash;
			tex->prev = NULL;
			tex->next = NULL;
			cached_elements++;
			cached_bytes += size;
		} else {
			break;
		}
	}
	vgl_log("%s:%d gpu_alloc_mapped_aligned failed with a requested size of %u bytes, cached %d textures to recover %d bytes.\n", __FILE__, __LINE__, size, cached_elements, cached_bytes);
	return cached_bytes;
}
#endif

// Port hook: drops optional caches held in the newlib heap, 0 when none are left
extern size_t gangstar_memory_relieve(size_t) __attribute__((weak));
// Port hook: texture block reserved at startup, NULL when none is left
extern void *gangstar_spill_get(size_t, size_t) __attribute__((weak));

static int unsafe_allocator_counter = 0;
static inline void gpu_force_gc(void) {
#if defined(HAVE_SINGLE_THREADED_GC) && !defined(HAVE_PTHREAD)
	// The GPU is idle here. Only already closed frames are released: rotating
	// the purge lists instead would reach the frame being recorded as soon as
	// a second allocation fails in it, freeing memory its scene still uses.
	gc_drain_retired();
#else
	sceKernelWaitSema(gc_mutex[1], 1, NULL);
	sceKernelSignalSema(gc_mutex[0], 1);
	sceKernelDelayThread(1000000);
#endif
}

#if defined(HAVE_SINGLE_THREADED_GC) && !defined(HAVE_PTHREAD)
#define FORCED_GC_CYCLES 1 // A single drain releases everything releasable
#else
#define FORCED_GC_CYCLES FRAME_PURGE_FREQ
#endif

void *gpu_alloc_mapped_aligned_unsafe_for_cpu(size_t alignment, size_t size) {
	// Performing a garbage collection cycle prior to attempting to allocate the memory again
	unsafe_allocator_counter++;
	if (unsafe_allocator_counter == 1) {
		glFinish();
	}
	gpu_force_gc();

	// Allocating requested memblock
	void *res = gpu_alloc_mapped_aligned_for_cpu_inner(alignment, size);

	// Iterating for as many as possible max pending garbage collector cycles
	if (!res && unsafe_allocator_counter < FORCED_GC_CYCLES) {
		res = gpu_alloc_mapped_aligned_unsafe_for_cpu(alignment, size);
	}

	return res;
}

void *gpu_alloc_mapped_aligned_unsafe_for_gpu(size_t alignment, size_t size) {
	// Performing a garbage collection cycle prior to attempting to allocate the memory again
	unsafe_allocator_counter++;
	if (unsafe_allocator_counter == 1) {
		// Ideally we'd want glFinish here, but this would cause a circular dependency if the allocation failing is related to a depthstencil surface allocation
		sceGxmFinish(gxm_context);
	}
	gpu_force_gc();

	// Allocating requested memblock
	void *res = gpu_alloc_mapped_aligned_for_gpu_inner(alignment, size);

	// Iterating for as many as possible max pending garbage collector cycles
	if (!res && unsafe_allocator_counter < FORCED_GC_CYCLES) {
		res = gpu_alloc_mapped_aligned_unsafe_for_gpu(alignment, size);
	}

	return res;
}

void *gpu_alloc_mapped_aligned_for_cpu(size_t alignment, size_t size) {
	void *res = gpu_alloc_mapped_aligned_for_cpu_inner(alignment, size);
	if (res)
		return res;

	// Optional caches go first: cheaper than waiting for the GPU
	while (use_extra_mem && gangstar_memory_relieve && gangstar_memory_relieve(size)) {
		res = vgl_memalign(alignment, size, VGL_MEM_EXTERNAL);
		if (res)
			return res;
	}

#ifdef HAVE_TEX_CACHE
	if (vgl_cache_old_textures(size) >= size) {
		return gpu_alloc_mapped_aligned_for_cpu(alignment, size);
	}
#endif

	// Attempt to force garbage collector in order to try to free some mem in an unsafe way
#ifdef LOG_ERRORS
	vgl_log("%s:%d gpu_alloc_mapped_aligned_for_cpu failed with a requested size of %u bytes, attempting to forcefully free required memory.\n", __FILE__, __LINE__, size);
#endif
	unsafe_allocator_counter = 0;
	res = gpu_alloc_mapped_aligned_unsafe_for_cpu(alignment, size);

#ifdef LOG_ERRORS
	if (!res) {
		vgl_log("%s:%d gpu_alloc_mapped_aligned_unsafe_for_cpu failed with a requested size of %u bytes.\n", __FILE__, __LINE__, size);
	} else {
		vgl_log("%s:%d gpu_alloc_mapped_aligned_unsafe_for_cpu successfully allocated the requested memory after forcing %d garbage collection cycles.\n", __FILE__, __LINE__, unsafe_allocator_counter);
	}
#endif

	return res;
}

void *gpu_alloc_mapped_aligned_for_gpu(size_t alignment, size_t size) {
	void *res = gpu_alloc_mapped_aligned_for_gpu_inner(alignment, size);
	if (res)
		return res;

	// Optional caches go first: cheaper than waiting for the GPU
	while (use_extra_mem && gangstar_memory_relieve && gangstar_memory_relieve(size)) {
		res = vgl_memalign(alignment, size, VGL_MEM_EXTERNAL);
		if (res)
			return res;
	}

#ifdef HAVE_TEX_CACHE
	if (vgl_cache_old_textures(size) >= size) {
		return gpu_alloc_mapped_aligned_for_gpu(alignment, size);
	}
#endif

	// Attempt to force garbage collector in order to try to free some mem in an unsafe way
#ifdef LOG_ERRORS
	vgl_log("%s:%d gpu_alloc_mapped_aligned_for_gpu failed with a requested size of %u bytes, attempting to forcefully free required memory.\n", __FILE__, __LINE__, size);
#endif
	unsafe_allocator_counter = 0;
	res = gpu_alloc_mapped_aligned_unsafe_for_gpu(alignment, size);
	if (!res && use_extra_mem && gangstar_spill_get)
		res = gangstar_spill_get(alignment, size);

#ifdef LOG_ERRORS
	if (!res) {
		vgl_log("%s:%d gpu_alloc_mapped_aligned_unsafe_for_gpu failed with a requested size of %u bytes.\n", __FILE__, __LINE__, size);
	} else {
		vgl_log("%s:%d gpu_alloc_mapped_aligned_unsafe_for_gpu successfully allocated the requested memory after forcing %d garbage collection cycles.\n", __FILE__, __LINE__, unsafe_allocator_counter);
	}
#endif

	return res;
}

void *gpu_vertex_usse_alloc_mapped(size_t size, unsigned int *usse_offset) {
	// Allocating memblock
	void *addr;
	if (use_vram_for_usse) {
		addr = gpu_alloc_mapped_aligned_for_gpu(4096, size);
	} else {
		addr = gpu_alloc_mapped_aligned_for_cpu(4096, size);
	}

	// Mapping memblock into sceGxm as vertex USSE memory
	sceGxmMapVertexUsseMemory(addr, size, usse_offset);

	// Returning memblock starting address
	return addr;
}

void gpu_vertex_usse_free_mapped(void *addr) {
	// Unmapping memblock from sceGxm as vertex USSE memory
	sceGxmUnmapVertexUsseMemory(addr);

	// Deallocating memblock
	vgl_free(addr);
}

void *gpu_fragment_usse_alloc_mapped(size_t size, unsigned int *usse_offset) {
	// Allocating memblock
	void *addr;
	if (use_vram_for_usse) {
		addr = gpu_alloc_mapped_aligned_for_gpu(4096, size);
	} else {
		addr = gpu_alloc_mapped_aligned_for_cpu(4096, size);
	}

	// Mapping memblock into sceGxm as fragment USSE memory
	sceGxmMapFragmentUsseMemory(addr, size, usse_offset);

	// Returning memblock starting address
	return addr;
}

void gpu_fragment_usse_free_mapped(void *addr) {
	// Unmapping memblock from sceGxm as fragment USSE memory
	sceGxmUnmapFragmentUsseMemory(addr);

	// Deallocating memblock
	vgl_free(addr);
}

static inline __attribute__((always_inline)) int tex_format_to_alignment(SceGxmTextureFormat format) {
	switch (format & 0x9F000000) {
	case SCE_GXM_TEXTURE_BASE_FORMAT_UBC2:
	case SCE_GXM_TEXTURE_BASE_FORMAT_UBC3:
		return 16;
	default:
		return 8;
	}
}

void *gpu_alloc_palette(const void *data, uint32_t w, uint32_t bpe) {
	// Allocating palette data buffer
	void *texture_palette = gpu_alloc_mapped_aligned_for_gpu(SCE_GXM_PALETTE_ALIGNMENT, 256 * sizeof(uint32_t));

	// Initializing palette
	if (data == NULL)
		vgl_memset(texture_palette, 0, 256 * sizeof(uint32_t));
	else if (bpe == 4)
		vgl_fast_memcpy(texture_palette, data, w * sizeof(uint32_t));

	// Returning palette
	return texture_palette;
}

void gpu_alloc_cube_texture(uint32_t w, uint32_t h, SceGxmTextureFormat format, SceGxmTransferFormat src_format, const void *data, texture *tex, uint8_t src_bpp, int index) {
	// If there's already a texture in passed texture object we first dealloc it
	if (tex->status == TEX_VALID && tex->faces_counter >= 6) {
		gpu_free_texture_data(tex);
		tex->faces_counter = 1;
	} else
		tex->faces_counter++;

	// Getting texture format bpp
	uint8_t bpp = tex_format_to_bytespp(format);

	// Allocating texture data buffer
	const int face_size = VGL_ALIGN(w, 8) * h * bpp;
	void *base_texture_data = tex->faces_counter == 1 ? gpu_alloc_mapped_for_gpu(face_size * 6) : tex->data;

	if (base_texture_data) {
		// Calculating face texture data pointer
		uint8_t *texture_data = (uint8_t *)base_texture_data + face_size * index;

		if (data) {
			const int tex_size = w * h * bpp;
			void *mapped_data = gpu_alloc_mapped_temp(tex_size);
			vgl_fast_memcpy(mapped_data, data, tex_size);
			SceGxmTransferFormat dst_fmt = tex_format_to_transfer(format);
			sceGxmTransferCopy(
				w, h, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
				src_format, SCE_GXM_TRANSFER_LINEAR,
				mapped_data, 0, 0, w * src_bpp,
				dst_fmt, SCE_GXM_TRANSFER_SWIZZLED,
				texture_data, 0, 0, VGL_ALIGN(w, 8) * bpp,
				NULL, 0, NULL);
		} else
			vgl_memset(texture_data, 0, face_size);

		// Initializing texture and validating it
		tex->mip_count = 0;
		vglInitCubeTexture(&tex->gxm_tex, base_texture_data, format, w, h, tex->mip_count);
		tex->palette_data = NULL;
		tex->status = TEX_VALID;
		tex->data = base_texture_data;
#ifndef TEXTURES_SPEEDHACK
		tex->last_frame = OBJ_NOT_USED;
#endif
#ifdef HAVE_TEX_CACHE
		mark_as_cacheable(tex)
#endif
	}
}

void gpu_alloc_texture(uint32_t w, uint32_t h, SceGxmTextureFormat format, const void *data, texture *tex, uint8_t src_bpp, uint32_t (*read_cb)(void *), void (*write_cb)(void *, uint32_t), GLboolean fast_store) {
	// If there's already a texture in passed texture object we first dealloc it
	if (tex->status == TEX_VALID)
		gpu_free_texture_data(tex);

	// Getting texture format bpp
	uint8_t bpp = tex_format_to_bytespp(format);

	// Allocating texture data buffer
	const int aligned_w = VGL_ALIGN(w, 8);
	const int tex_size = aligned_w * h * bpp;
	void *texture_data = gpu_alloc_mapped_for_gpu(tex_size);

	if (texture_data) {
		// Initializing texture data buffer
		if (data) {
			uint8_t *src = (uint8_t *)data;
			uint8_t *dst;
			if (fast_store) { // Internal Format and Data Format are the same, we can just use vgl_fast_memcpy for better performance
				if (aligned_w == w) // Texture size is already aligned, we can use a single vgl_fast_memcpy for better performance
					vgl_fast_memcpy(texture_data, src, tex_size);
				else {
					uint32_t line_size = w * bpp;
					for (int i = 0; i < h; i++) {
						dst = ((uint8_t *)texture_data) + (aligned_w * bpp) * i;
						vgl_fast_memcpy(dst, src, line_size);
						src += line_size;
					}
				}
			} else { // Different internal and data formats, we need to go with slower callbacks system
				for (int i = 0; i < h; i++) {
					dst = ((uint8_t *)texture_data) + (aligned_w * bpp) * i;
					for (int j = 0; j < w; j++) {
						uint32_t clr = read_cb(src);
						write_cb(dst, clr);
						src += src_bpp;
						dst += bpp;
					}
				}
			}
		} else
			vgl_memset(texture_data, 0, tex_size);

		// Initializing texture and validating it
		tex->mip_count = 1;
		vglInitLinearTexture(&tex->gxm_tex, texture_data, format, w, h, tex->mip_count);
		if ((format & 0x9F000000U) == SCE_GXM_TEXTURE_BASE_FORMAT_P8)
			tex->palette_data = color_table;
		else
			tex->palette_data = NULL;
		tex->status = TEX_VALID;
		tex->data = texture_data;
#ifndef TEXTURES_SPEEDHACK
		tex->last_frame = OBJ_NOT_USED;
#endif
#ifdef HAVE_TEX_CACHE
		mark_as_cacheable(tex)
#endif
	}
}

void gpu_alloc_paletted_texture(int32_t level, uint32_t w, uint32_t h, SceGxmTextureFormat format, const void *data, texture *tex, uint8_t src_bpp, uint32_t (*read_cb)(void *)) {
	// If there's already a texture in passed texture object we first dealloc it
	if (tex->status == TEX_VALID)
		gpu_free_texture_data(tex);

	// Check if the texture is P8
	uint8_t is_p8 = tex_format_to_bytespp(format);
	uint32_t orig_w = w;
	uint32_t orig_h = h;

	// Calculating texture data buffer size
	uint32_t tex_size = 0;
	for (int j = 0; j <= level; j++) {
		tex_size += is_p8 ? (w * h) : (w * h / 2);
		w /= 2;
		h /= 2;
	}

	// Allocating texture and palette data buffers
	int num_entries = is_p8 ? 256 : 16;
	tex->palette_data = gpu_alloc_mapped_aligned_for_gpu(SCE_GXM_PALETTE_ALIGNMENT, num_entries * sizeof(uint32_t));
	tex->data = gpu_alloc_mapped_for_gpu(tex_size);

	// Populating palette data
	uint32_t *palette_data = (uint32_t *)tex->palette_data;
	if (data) {
		uint8_t *src = (uint8_t *)data;
		for (int i = 0; i < num_entries; i++) {
			palette_data[i] = read_cb(src);
			src += src_bpp;
		}

		// Populating texture data
		if (is_p8)
			vgl_fast_memcpy(tex->data, src, tex_size);
		else {
			uint8_t *dst = (uint8_t *)tex->data;
			for (int i = 0; i < tex_size; i++) {
				dst[i] = ((src[i] & 0x0F) << 4) | (src[i] >> 4);
			}
		}
	} else {
		vgl_memset(palette_data, 0, num_entries * sizeof(uint32_t));
		vgl_memset(tex->data, 0, tex_size);
	}

	// Initializing texture and validating it
	tex->mip_count = level + 1;
	vglInitLinearTexture(&tex->gxm_tex, tex->data, format, orig_w, orig_h, tex->mip_count);
	tex->status = TEX_VALID;
#ifndef TEXTURES_SPEEDHACK
	tex->last_frame = OBJ_NOT_USED;
#endif
#ifdef HAVE_TEX_CACHE
	mark_as_cacheable(tex)
#endif
}

static inline __attribute__((always_inline)) int gpu_get_compressed_mip_size(int level, int width, int height, SceGxmTextureFormat format) {
	switch (format) {
	case SCE_GXM_TEXTURE_FORMAT_PVRT2BPP_1BGR:
	case SCE_GXM_TEXTURE_FORMAT_PVRT2BPP_ABGR:
		return (MAX(width, 16) * MAX(height, 8) * 2 + 7) / 8;
	case SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_1BGR:
	case SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_ABGR:
		return (MAX(width, 8) * MAX(height, 8) * 4 + 7) / 8;
	case SCE_GXM_TEXTURE_FORMAT_PVRTII2BPP_ABGR:
		return ceil(width / 8.0) * ceil(height / 4.0) * 8;
	case SCE_GXM_TEXTURE_FORMAT_PVRTII4BPP_ABGR:
		return ((width + 3) / 4) * ((height + 3) / 4) * 8;
	case SCE_GXM_TEXTURE_FORMAT_UBC1_1BGR:
	case SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR:
	case SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR:
	case SCE_GXM_TEXTURE_FORMAT_UBC4_R:
		return ((width + 3) / 4) * ((height + 3) / 4) * 8;
	case SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR:
	case SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR:
	case SCE_GXM_TEXTURE_FORMAT_UBC5_GR:
		return ((width + 3) / 4) * ((height + 3) / 4) * 16;
	default:
		return 0;
	}
}

static inline __attribute__((always_inline)) int gpu_get_compressed_mipchain_size(int level, int width, int height, SceGxmTextureFormat format) {
	int size = 0;

	for (int currentLevel = 0; currentLevel <= level; currentLevel++) {
		size += gpu_get_compressed_mip_size(currentLevel, width, height, format);
		if (width > 1)
			width /= 2;
		if (height > 1)
			height /= 2;
	}

	return size;
}

static inline __attribute__((always_inline)) int gpu_get_compressed_mip_offset(int level, int width, int height, SceGxmTextureFormat format) {
	return gpu_get_compressed_mipchain_size(level - 1, width, height, format);
}

void gpu_alloc_compressed_cube_texture(uint32_t w, uint32_t h, SceGxmTextureFormat format, uint32_t image_size, const void *data, texture *tex, uint8_t src_bpp, GLboolean uncompressed, int index) {
	// If there's already a texture in passed texture object we first dealloc it
	if (tex->status == TEX_VALID && tex->faces_counter >= 6) {
		gpu_free_texture_data(tex);
		tex->faces_counter = 1;
	} else
		tex->faces_counter++;

	// Calculating swizzled compressed texture size on memory
	if (!image_size)
		image_size = gpu_get_compressed_mip_size(0, w, h, format);

	const uint32_t aligned_width = nearest_po2(w);
	const uint32_t aligned_height = nearest_po2(h);
	uint32_t max_width, max_height, aligned_max_width, aligned_max_height;
	max_width = w;
	max_height = h;
	aligned_max_width = aligned_width;
	aligned_max_height = aligned_height;

	// Allocating texture data buffer
	const int mip_offset = gpu_get_compressed_mip_offset(0, aligned_max_width, aligned_max_height, format);
	const int face_size = gpu_get_compressed_mipchain_size(0, aligned_max_width, aligned_max_height, format);
	const int mip_size = face_size - mip_offset;
	void *base_texture_data = tex->faces_counter == 1 ? gpu_alloc_mapped_for_gpu(face_size * 6) : tex->data;
	void *texture_data = (uint8_t *)base_texture_data + face_size * index;

	// Initializing texture data buffer
	if (texture_data) {
		void *mip_data = (void *)((uint8_t *)texture_data + mip_offset);
		if (data) {
			if (uncompressed) {
				// Performing swizzling and DXT compression
				uint8_t alignment = tex_format_to_alignment(format);
				dxt_compress(mip_data, (uint8_t *)data, aligned_width, aligned_height, alignment == 16);
			} else {
				// Perform swizzling if necessary.
				switch (format) {
				case SCE_GXM_TEXTURE_FORMAT_PVRT2BPP_1BGR:
				case SCE_GXM_TEXTURE_FORMAT_PVRT2BPP_ABGR:
				case SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_1BGR:
				case SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_ABGR:
					vgl_fast_memcpy(mip_data, data, image_size);
					break;
				case SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR:
				case SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR:
				case SCE_GXM_TEXTURE_FORMAT_UBC5_GR:
					if (aligned_width == w && aligned_height == h && h <= 2048 && w <= 2048) {
#ifdef TEXTURE_UPLOADS_SPEEDHACK
						void *mapped_src = data;
#else
						void *mapped_src = gpu_alloc_mapped_temp(image_size);
						vgl_fast_memcpy(mapped_src, data, image_size);
#endif
						sceGxmTransferCopy(w / 4, h / 4, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
							SCE_GXM_TRANSFER_FORMAT_RAW128, SCE_GXM_TRANSFER_LINEAR, mapped_src, 0, 0, w * 4,
							SCE_GXM_TRANSFER_FORMAT_RAW128, SCE_GXM_TRANSFER_SWIZZLED, mip_data, 0, 0, w * 4, NULL, 0, NULL);
					} else {
						SwizzleTexData128Bpp((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 4), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 4), ALIGNBLOCK(MIN(aligned_width, aligned_height), 4));
					}
					break;
				case SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR:
					SwizzleTexDataETC1((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 4), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 4), ALIGNBLOCK(MIN(aligned_width, aligned_height), 4));
					break;
				case SCE_GXM_TEXTURE_FORMAT_PVRTII2BPP_ABGR:
					if (aligned_width == w && aligned_height == h && h <= 2048) {
#ifdef TEXTURE_UPLOADS_SPEEDHACK
						void *mapped_src = data;
#else
						void *mapped_src = gpu_alloc_mapped_temp(image_size);
						vgl_fast_memcpy(mapped_src, data, image_size);
#endif
						sceGxmTransferCopy(w / 8, h / 4, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_LINEAR, mapped_src, 0, 0, w,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_SWIZZLED, mip_data, 0, 0, w, NULL, 0, NULL);
					} else {
						SwizzleTexData64Bpp((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 8), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 8), MIN(ALIGNBLOCK(aligned_width, 8), ALIGNBLOCK(aligned_height, 4)));
					}
					break;
				default:
					if (aligned_width == w && aligned_height == h && h <= 2048) {
#ifdef TEXTURE_UPLOADS_SPEEDHACK
						void *mapped_src = data;
#else
						void *mapped_src = gpu_alloc_mapped_temp(image_size);
						vgl_fast_memcpy(mapped_src, data, image_size);
#endif
						sceGxmTransferCopy(w / 4, h / 4, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_LINEAR, mapped_src, 0, 0, w * 2,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_SWIZZLED, mip_data, 0, 0, w * 2, NULL, 0, NULL);
					} else {
						SwizzleTexData64Bpp((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 4), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 4), ALIGNBLOCK(MIN(aligned_width, aligned_height), 4));
					}
					break;
				}
			}
		} else
			vgl_memset(mip_data, 0, mip_size);

		// Initializing texture and validating it
		tex->mip_count = 0;
		vglInitCubeTexture(&tex->gxm_tex, base_texture_data, format, w, h, tex->mip_count);
		tex->palette_data = NULL;
		tex->status = TEX_VALID;
		tex->data = base_texture_data;
#ifndef TEXTURES_SPEEDHACK
		tex->last_frame = OBJ_NOT_USED;
#endif
#ifdef HAVE_TEX_CACHE
		mark_as_cacheable(tex)
#endif
	}
}

static int gpu_keep_etc_prefix(texture *tex,int level,SceGxmTextureFormat format) {
#ifdef VGL_ETC1_OOM_FALLBACK
    // Port compatibility policy: the engine rejects an entire texture on any
    // GL error. Keep successfully uploaded levels usable after tail OOM.
    // Never claim missing levels, suppress a base failure, or allow a hole.
    if (format!=SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR || level<=0 ||
        tex->status!=TEX_VALID || !tex->data || !tex->mip_count ||
        level<tex->mip_count || vglGetTexFormat(&tex->gxm_tex)!=format) return 0;
    tex->compressed_mip_failed=1;
    vglSetTexMipmapCount(&tex->gxm_tex,tex->use_mips?tex->mip_count:1);
#ifdef VGL_UPLOAD_STAGES
    extern void gangstar_texture_prefix_fallback(const void *,int,unsigned) __attribute__((weak));
    if (gangstar_texture_prefix_fallback)
        gangstar_texture_prefix_fallback(tex,level,tex->mip_count);
#endif
    return 1;
#else
    (void)tex;(void)level;(void)format;return 0;
#endif
}

// Set by the port around uploads of ETC1 levels it swizzled itself (power-of-two
// levels, SwizzleTexDataETC1 with the same arguments as below).
int vgl_etc1_preswizzled;

void gpu_alloc_compressed_texture(int32_t mip_level, uint32_t w, uint32_t h, SceGxmTextureFormat format, uint32_t image_size, const void *data, texture *tex, uint8_t src_bpp, GLboolean uncompressed) {
    const int profile_etc=(format==SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR);
    uint64_t profile_begin=upload_clock(profile_etc);
    // Keep the old base until its replacement has actually been allocated.
    // On OOM it remains usable, and mismatching later mips are rejected below.

    upload_stage(0,profile_begin,0);
    profile_begin=upload_clock(profile_etc);
	// Calculating swizzled compressed texture size on memory
	if (!image_size)
		image_size = gpu_get_compressed_mip_size(mip_level, w, h, format);

#ifdef VGL_ETC1_OOM_FALLBACK
	if (profile_etc && !uncompressed) {
		const int mapped = vgl_etc1_base_map(&tex->etc1_base, &mip_level, w, h);
		if (mapped == VGL_ETC1_IGNORE)
			return;
		if (mapped == VGL_ETC1_REJECT) {
			SET_GL_ERROR(GL_INVALID_VALUE)
		}
	}
#endif
	const uint32_t aligned_width = nearest_po2(w);
	const uint32_t aligned_height = nearest_po2(h);
	uint32_t max_width, max_height, aligned_max_width, aligned_max_height;
	if (!mip_level) {
		max_width = w;
		max_height = h;
		aligned_max_width = aligned_width;
		aligned_max_height = aligned_height;
	} else {
		if (tex->status != TEX_VALID || !tex->data) {
			SET_GL_ERROR(GL_INVALID_OPERATION)
		}
		vglGetTexSizes(&tex->gxm_tex, &max_width, &max_height);
		if (!vgl_compressed_mip_matches(mip_level, max_width, max_height, w, h)) {
#ifdef VGL_UPLOAD_STAGES
            if (gangstar_upload_layout_error)
                gangstar_upload_layout_error(mip_level,max_width,max_height,w,h);
#endif
			SET_GL_ERROR(GL_INVALID_VALUE)
		}
		aligned_max_width = nearest_po2(max_width);
		aligned_max_height = nearest_po2(max_height);
	}

#ifdef VGL_ETC1_OOM_FALLBACK
    // A skipped level must not be followed by a later published level with
    // an uninitialized gap. A successful new base starts a fresh chain.
    if (mip_level && profile_etc && !uncompressed &&
        tex->compressed_mip_failed && mip_level>=tex->mip_count) return;
#endif

	// Allocating texture data buffer
	const int mip_offset = gpu_get_compressed_mip_offset(mip_level, aligned_max_width, aligned_max_height, format);
	const int tex_size = gpu_get_compressed_mipchain_size(mip_level, aligned_max_width, aligned_max_height, format);
	const int mip_size = tex_size - mip_offset;
#ifdef VGL_UPLOAD_STAGES
    // Explicit one-shot diagnostic only. Reproduce a failed mip extension
    // before allocation or writes, preserving normal GL error behavior.
    if (profile_etc && gangstar_texture_fault_inject &&
        gangstar_texture_fault_inject(tex,mip_level,max_width,max_height)) {
        if (gangstar_texture_alloc_failure)
            gangstar_texture_alloc_failure(tex,mip_level,w,h,tex_size);
        if (!uncompressed && gpu_keep_etc_prefix(tex,mip_level,format)) return;
        SET_GL_ERROR(GL_OUT_OF_MEMORY)
    }
#endif

	int mip_count, tex_width, tex_height;
	void *texture_data;
	// sceClibMspaceRealloc/newlib realloc free the old block immediately when
	// they move it. If the texture was drawn in the last few frames the GPU may
	// still read that block, and a later allocation can overwrite it. In that
	// case copy into fresh storage and retire the old block through the GC.
#ifndef TEXTURES_SPEEDHACK
	const int in_flight = tex->last_frame != OBJ_NOT_USED && tex->last_frame != OBJ_CACHED &&
		vgl_framecount - tex->last_frame <= FRAME_PURGE_FREQ;
#else
	const int in_flight = 1;
#endif
	if (mip_level) {
		mip_count = tex->mip_count - 1;
		tex_width = max_width;
		tex_height = max_height;

		if (mip_count >= mip_level)
			texture_data = tex->data;
		else {
            size_t allocation_size=tex_size;
#ifdef VGL_ETC1_RESERVE_MIPS
            const int reserve_etc=profile_etc && !uncompressed &&
                vglGetTexFormat(&tex->gxm_tex)==SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR;
            allocation_size=vgl_etc1_mip_reserve(reserve_etc,mip_level,max_width,max_height,tex_size);
            const int reserve_layout=vgl_etc1_reserve_layout(reserve_etc,mip_level,max_width,max_height);
            const size_t available=reserve_layout?vgl_malloc_usable_size(tex->data):0;
            if (reserve_layout && available>=(size_t)tex_size) {
                texture_data=tex->data;
                upload_stage(5,upload_clock(profile_etc),tex_size);
            } else
#endif
            {
                texture_data=in_flight?NULL:vgl_realloc(tex->data,allocation_size);
                if (!texture_data && allocation_size!=(size_t)tex_size) {
                    upload_stage(6,upload_clock(profile_etc),allocation_size);
#if defined(VGL_UPLOAD_STAGES) && defined(VGL_ETC1_RESERVE_MIPS)
                    if (gangstar_upload_fallback) {
                        vglMemType pool=vgl_mem_get_type_by_addr(tex->data);
                        gangstar_upload_fallback(mip_level,max_width,max_height,available,tex_size,
                            allocation_size,pool,vgl_mem_get_free_space(pool));
                    }
#endif
                    // Try a fresh complete chain across the normal mapped
                    // pools before abandoning reservation. This inner helper
                    // never forces garbage collection or waits for the GPU.
                    texture_data=gpu_alloc_mapped_aligned_for_gpu_inner(MEM_ALIGNMENT,allocation_size);
                    if (texture_data) {
                        const int old_data_size=gpu_get_compressed_mipchain_size(mip_count,aligned_max_width,aligned_max_height,format);
                        vgl_memcpy(texture_data,tex->data,old_data_size);
                        gpu_free_texture_data(tex);
                        upload_stage(7,upload_clock(profile_etc),allocation_size);
                    } else {
                        upload_stage(8,upload_clock(profile_etc),allocation_size);
                        allocation_size=tex_size;
                        texture_data=in_flight?NULL:vgl_realloc(tex->data,allocation_size);
                    }
                }
                if (!texture_data) {
                    // Reallocation in the same mspace failed, try manually.
                    texture_data=gpu_alloc_mapped_for_gpu(allocation_size);
                    if (!texture_data) {
#ifdef VGL_UPLOAD_STAGES
                        if (gangstar_texture_alloc_failure)
                            gangstar_texture_alloc_failure(tex,mip_level,w,h,allocation_size);
#endif
                        if (!uncompressed && gpu_keep_etc_prefix(tex,mip_level,format)) return;
                        SET_GL_ERROR(GL_OUT_OF_MEMORY)
                    }
                    const int old_data_size=gpu_get_compressed_mipchain_size(mip_count,aligned_max_width,aligned_max_height,format);
                    vgl_memcpy(texture_data,tex->data,old_data_size);
                    gpu_free_texture_data(tex);
                }
                if (allocation_size!=(size_t)tex_size)
                    upload_stage(4,upload_clock(profile_etc),allocation_size);
            }
			// Only this uploaded level becomes visible, not the reserved tail.
			mip_count = mip_level;
		}
	} else {
		mip_count = mip_level;
		tex_width = w;
		tex_height = h;
        texture_data = NULL;
#ifdef VGL_ETC1_RESERVE_MIPS
        const size_t initial_size=vgl_etc1_mip_reserve(profile_etc && !uncompressed,0,w,h,tex_size);
        if (initial_size>(size_t)tex_size) {
            // Reservation must not force GC/GPU waits. If spare mapped memory
            // is unavailable, retain the original base-only allocation path.
            texture_data=gpu_alloc_mapped_aligned_for_gpu_inner(MEM_ALIGNMENT,initial_size);
            if (texture_data)
                upload_stage(4,upload_clock(profile_etc),initial_size);
        }
#endif
        if (!texture_data)
            texture_data = gpu_alloc_mapped_for_gpu(tex_size);
        if (!texture_data) {
#ifdef VGL_UPLOAD_STAGES
            if (gangstar_texture_alloc_failure)
                gangstar_texture_alloc_failure(tex,mip_level,w,h,tex_size);
#endif
#ifdef VGL_ETC1_OOM_FALLBACK
            if (profile_etc && !uncompressed && vgl_etc1_base_drop(&tex->etc1_base,w,h)) return;
#endif
            SET_GL_ERROR(GL_OUT_OF_MEMORY)
        }
		if (texture_data && tex->status == TEX_VALID)
			gpu_free_texture_data(tex);
	}

    upload_stage(1,profile_begin,image_size);
	// Initializing texture data buffer
	if (texture_data) {
		void *mip_data = (void *)((uint8_t *)texture_data + mip_offset);
		if (data) {
			if (uncompressed) {
				// Performing swizzling and DXT compression
				uint8_t alignment = tex_format_to_alignment(format);
				dxt_compress(mip_data, (uint8_t *)data, aligned_width, aligned_height, alignment == 16);
			} else {
				// Perform swizzling if necessary.
				switch (format) {
				case SCE_GXM_TEXTURE_FORMAT_PVRT2BPP_1BGR:
				case SCE_GXM_TEXTURE_FORMAT_PVRT2BPP_ABGR:
				case SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_1BGR:
				case SCE_GXM_TEXTURE_FORMAT_PVRT4BPP_ABGR:
					vgl_fast_memcpy(mip_data, data, image_size);
					break;
				case SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR:
				case SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR:
				case SCE_GXM_TEXTURE_FORMAT_UBC5_GR:
					if (aligned_width == w && aligned_height == h && h <= 2048 && w <= 2048) {
#ifdef TEXTURE_UPLOADS_SPEEDHACK
						void *mapped_src = data;
#else
						void *mapped_src = gpu_alloc_mapped_temp(image_size);
						vgl_fast_memcpy(mapped_src, data, image_size);
#endif
						sceGxmTransferCopy(w / 4, h / 4, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
							SCE_GXM_TRANSFER_FORMAT_RAW128, SCE_GXM_TRANSFER_LINEAR, mapped_src, 0, 0, w * 4,
							SCE_GXM_TRANSFER_FORMAT_RAW128, SCE_GXM_TRANSFER_SWIZZLED, mip_data, 0, 0, w * 4, NULL, 0, NULL);
					} else {
						SwizzleTexData128Bpp((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 4), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 4), ALIGNBLOCK(MIN(aligned_width, aligned_height), 4));
					}
					break;
                case SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR:
                    profile_begin=upload_clock(profile_etc);
                    // Already in GPU order (swizzled by the caller off the GL thread).
                    if (vgl_etc1_preswizzled && aligned_width == w && aligned_height == h && (int)image_size == mip_size)
                        vgl_fast_memcpy(mip_data, data, image_size);
                    else
					SwizzleTexDataETC1((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 4), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 4), ALIGNBLOCK(MIN(aligned_width, aligned_height), 4));
                    upload_stage(2,profile_begin,image_size);
					break;
				case SCE_GXM_TEXTURE_FORMAT_PVRTII2BPP_ABGR:
					if (aligned_width == w && aligned_height == h && h <= 2048) {
#ifdef TEXTURE_UPLOADS_SPEEDHACK
						void *mapped_src = data;
#else
						void *mapped_src = gpu_alloc_mapped_temp(image_size);
						vgl_fast_memcpy(mapped_src, data, image_size);
#endif
						sceGxmTransferCopy(w / 8, h / 4, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_LINEAR, mapped_src, 0, 0, w,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_SWIZZLED, mip_data, 0, 0, w, NULL, 0, NULL);
					} else {
						SwizzleTexData64Bpp((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 8), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 8), MIN(ALIGNBLOCK(aligned_width, 8), ALIGNBLOCK(aligned_height, 4)));
					}
					break;
				default:
					if (aligned_width == w && aligned_height == h && h <= 2048) {
#ifdef TEXTURE_UPLOADS_SPEEDHACK
						void *mapped_src = data;
#else
						void *mapped_src = gpu_alloc_mapped_temp(image_size);
						vgl_fast_memcpy(mapped_src, data, image_size);
#endif
						sceGxmTransferCopy(w / 4, h / 4, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_LINEAR, mapped_src, 0, 0, w * 2,
							SCE_GXM_TRANSFER_FORMAT_RAW64, SCE_GXM_TRANSFER_SWIZZLED, mip_data, 0, 0, w * 2, NULL, 0, NULL);
					} else {
						SwizzleTexData64Bpp((uint8_t *)mip_data, (uint8_t *)data, 0, 0, ALIGNBLOCK(w, 4), ALIGNBLOCK(h, 4), ALIGNBLOCK(w, 4), MIN(ALIGNBLOCK(aligned_width, 4), ALIGNBLOCK(aligned_height, 4)));
					}
					break;
				}
			}
		} else {
			vgl_memset(mip_data, 0, mip_size);
		}

        profile_begin=upload_clock(profile_etc);
		// Initializing texture and validating it
		tex->mip_count = mip_count + 1;
#ifdef VGL_ETC1_OOM_FALLBACK
        if (!mip_level) tex->compressed_mip_failed=0;
        if (!mip_level) tex->etc1_base.pending=0;
#endif
		vglInitSwizzledTexture(&tex->gxm_tex, texture_data, format, tex_width, tex_height, tex->use_mips ? tex->mip_count : 0);
		tex->palette_data = NULL;
		tex->status = TEX_VALID;
		tex->data = texture_data;
#ifdef VGL_UPLOAD_STAGES
        if (!mip_level && gangstar_texture_base_uploaded)
            gangstar_texture_base_uploaded(tex,texture_data,tex_width,tex_height,format);
#endif
#ifndef TEXTURES_SPEEDHACK
		tex->last_frame = OBJ_NOT_USED;
#endif
#ifdef HAVE_TEX_CACHE
		mark_as_cacheable(tex)
#endif
        upload_stage(3,profile_begin,image_size);
	}
}

void gpu_alloc_mipmaps(int level, texture *tex) {
	// Getting current mipmap count in passed texture
	int count = tex->mip_count - 1;

	// Checking if we need at least one more new mipmap level
	if ((level > count) || (level < 0)) { // Note: level < 0 means we will use max possible mipmaps level

		// Getting textures info and calculating bpp
		SceGxmTextureFormat format = vglGetTexFormat(&tex->gxm_tex);
		uint32_t bpp = tex_format_to_bytespp(format);
		uint32_t orig_w, orig_h;
		vglGetTexSizes(&tex->gxm_tex, &orig_w, &orig_h);
		uint32_t w = nearest_po2(orig_w);
		uint32_t h = nearest_po2(orig_h);

		// Calculating new texture data buffer size
		uint32_t jumps[16];
		uint32_t size = 0;
		if (level < 0 || count <= 0) {
			int mips = 0;
			while ((w > 1) && (h > 1)) {
				jumps[mips] = MAX(w, 8) * h * bpp;
				size += jumps[mips];
				w /= 2;
				h /= 2;
				mips++;
			}
			jumps[mips] = MAX(w, 8) * h * bpp;
			size += jumps[mips];
			if (level < 0)
				level = mips;
			else
				level++;
		} else {
			for (int j = 0; j < level; j++) {
				jumps[j] = MAX(w, 8) * h * bpp;
				w /= 2;
				h /= 2;
			}
			level++;
		}

		// Calculating needed sceGxmTransfer format for the downscale process
		SceGxmTransferFormat fmt = tex_format_to_transfer(format);

		// Reallocating texture with full mipchain size
		void *texture_data = count <= 0 ? vgl_realloc(tex->data, size) : tex->data;
		if (count <= 0 && !texture_data) {
			// Reallocation in the same mspace failed, try manually.
			texture_data = gpu_alloc_mapped_for_gpu(size);
			vgl_memcpy(texture_data, tex->data, VGL_ALIGN(orig_w, 8) * orig_h * bpp);
			gpu_free_texture_data(tex);
		}

		// Performing a chain downscale process to generate requested mipmaps
		uint8_t *curPtr = (uint8_t *)texture_data;
		uint32_t curWidth = orig_w;
		uint32_t curHeight = orig_h;
		if (curWidth % 2)
			curWidth--;
		if (curHeight % 2)
			curHeight--;
		for (int j = 0; j < level - 1; j++) {
			if (curWidth <= 1 || curHeight <= 1)
				break;
			uint32_t curSrcStride = VGL_ALIGN(curWidth, 8);
			uint32_t curDstStride = VGL_ALIGN(curWidth >> 1, 8);
			uint8_t *dstPtr = curPtr + jumps[j];
			if (curWidth <= 1024 && curHeight <= 1024) {
				sceGxmTransferDownscale(
					fmt, curPtr, 0, 0,
					curWidth, curHeight,
					curSrcStride * bpp,
					fmt, dstPtr, 0, 0,
					curDstStride * bpp,
					NULL, 0, NULL);
			} else { // sceGxmTransferDownscale doesn't support higher sizes, so we go for CPU downscaling
				for (int y = 0, y2 = 0; y < curHeight; y += 2, y2++) {
					uint8_t *srcLine = curPtr + curSrcStride * bpp * y;
					uint8_t *dstLine = dstPtr + curDstStride * bpp * y2;
					for (int x = 0, x2 = 0; x < curWidth; x += 2, x2++) {
						sceClibMemcpy(dstLine + x2 * bpp, srcLine + x * bpp, bpp);
					}
				}
			}
			curPtr = dstPtr;
			curWidth /= 2;
			curHeight /= 2;
		}

		// Initializing texture in sceGxm
		tex->mip_count = level;
		vglInitLinearTexture(&tex->gxm_tex, texture_data, format, orig_w, orig_h, tex->use_mips ? tex->mip_count : 0);
		tex->palette_data = NULL;
		tex->status = TEX_VALID;
		tex->data = texture_data;
#ifndef TEXTURES_SPEEDHACK
		tex->last_frame = OBJ_NOT_USED;
#endif
#ifdef HAVE_TEX_CACHE
		mark_as_cacheable(tex)
#endif
	}
}

void gpu_free_palette(void *pal) {
	// Deallocating palette memblock and object
	if (pal != NULL)
		vgl_free(pal);
}

void gpu_alloc_planar_texture(uint32_t w, uint32_t h, SceGxmTextureFormat format, const void *data, texture *tex) {
	// If there's already a texture in passed texture object we first dealloc it
	if (tex->status == TEX_VALID)
		gpu_free_texture_data(tex);

	// Allocating texture data buffer
	const int plane_w = MAX(nearest_po2(w), 8);
	const int plane_h = nearest_po2(h);
	const int half_plane_w = MAX(nearest_po2(w / 2), 8);
	const int half_plane_h = MAX(nearest_po2(h / 2), 8);
	const int half_w = w / 2;
	const int half_h = h / 2;
	const int aligned_w = VGL_ALIGN(w, 8);
	const int aligned_half_w = VGL_ALIGN(w / 2, 8);
	const int tex_size = plane_w * plane_h + half_plane_w * half_plane_h * 2;
	void *texture_data = gpu_alloc_mapped_for_gpu(tex_size);

	if (texture_data != NULL) {
		// Initializing texture data buffer
		if (data != NULL) {
			if (plane_w == w && half_plane_w == half_w) // Texture size is already aligned, we can use a single vgl_fast_memcpy for better performance
				vgl_fast_memcpy(texture_data, data, tex_size);
			else if ((format & 0x9F000000) == SCE_GXM_TEXTURE_BASE_FORMAT_YUV420P3) {
				uint8_t *src_y = (uint8_t *)data;
				uint8_t *src_u = src_y + w * h;
				uint8_t *src_v = src_u + half_w * half_h;
				uint8_t *dst_y = (uint8_t *)texture_data;
				uint8_t *dst_u = dst_y + plane_w * plane_h;
				uint8_t *dst_v = dst_u + half_plane_w * half_plane_h;

				if (aligned_w == w && aligned_half_w == half_w) { // Plane size is already aligned, we can use a single vgl_fast_memcpy for better performance
					vgl_fast_memcpy(dst_y, src_y, w * h);
					vgl_fast_memcpy(dst_u, src_u, half_w * half_h);
					vgl_fast_memcpy(dst_v, src_v, half_w * half_h);
				} else {
					// Copy two Y rows and one UV row at a time
					for (int i = 0; i < half_h; i++) {
						vgl_fast_memcpy(dst_y, src_y, w);
						vgl_fast_memcpy(dst_u, src_u, half_w);
						vgl_fast_memcpy(dst_v, src_v, half_w);
						src_y += w;
						src_u += half_w;
						src_v += half_w;
						dst_y += aligned_w;
						dst_u += aligned_half_w;
						dst_v += aligned_half_w;
						vgl_fast_memcpy(dst_y, src_y, w);
						src_y += w;
						dst_y += aligned_w;
					}
				}
			} else {
				uint8_t  *src_y = (uint8_t *)data;
				uint16_t *src_uv = (uint16_t *)(src_y + w * h);
				uint8_t  *dst_y = (uint8_t *)texture_data;
				uint16_t *dst_uv = (uint16_t *)(dst_y + plane_w * plane_h);

				if (aligned_w == w && aligned_half_w == half_w) { // Plane size is already aligned, we can use a single vgl_fast_memcpy for better performance
					vgl_fast_memcpy(dst_y, src_y, w * h);
					vgl_fast_memcpy(dst_uv, src_uv, half_w * half_h * sizeof(uint16_t));
				} else {
					// Copy two Y rows and one UV row at a time
					for (int i = 0; i < half_h; i++) {
						vgl_fast_memcpy(dst_y, src_y, w);
						vgl_fast_memcpy(dst_uv, src_uv, half_w * sizeof(uint16_t));
						src_y += w;
						src_uv += half_w;
						dst_y += aligned_w;
						dst_uv += aligned_half_w;
						vgl_fast_memcpy(dst_y, src_y, w);
						src_y += w;
						dst_y += aligned_w;
					}
				}
			}
		} else
			vgl_memset(texture_data, 0, tex_size);

		// Initializing texture and validating it
		tex->mip_count = 1;
		vglInitLinearTexture(&tex->gxm_tex, texture_data, format, w, h, tex->mip_count);
		tex->palette_data = NULL;
		tex->status = TEX_VALID;
		tex->data = texture_data;
#ifndef TEXTURES_SPEEDHACK
		tex->last_frame = 0xFFFFFFFF;
#endif
#ifdef HAVE_TEX_CACHE
		mark_as_cacheable(tex)
#endif
	}
}

// Memory for a whole ETC1 chain (see vglEtc1ChainInstall), as large as an upload
// would reserve. Never collects garbage or waits for the GPU (NULL: no room).
void *vglEtc1ChainAlloc(uint32_t width, uint32_t height, uint32_t levels) {
	size_t size = 0;
	uint32_t w = width, h = height;
	for (uint32_t i = 0; i < levels; ++i) {
		size += ((w + 3) / 4) * ((h + 3) / 4) * 8;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
#ifdef VGL_ETC1_RESERVE_MIPS
	size = vgl_etc1_mip_reserve(1, 0, width, height, size);
#endif
	return gpu_alloc_mapped_aligned_for_gpu_inner(MEM_ALIGNMENT, size);
}
