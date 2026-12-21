#ifndef GANGSTAR_MATERIAL_REUSE_H
#define GANGSTAR_MATERIAL_REUSE_H
#include <stdint.h>
#include <string.h>

/* Batch-material clone reuse (GANGSTAR_MATERIAL_CLONE_REUSE).
 *
 * While batching, IVideoDriver::setMaterial keeps a heap clone of the current
 * material (driver +280), its source (+284) and pass (+288). If the same
 * material comes back with its parameters flagged dirty for the current
 * technique, the driver destroys the clone and clones it again: on the Vita
 * that is ~89% of all clones (about 125 a frame), because the game re-sets
 * parameters to the values they already hold.
 *
 * setMaterial keeps the clone only when the material is clean for its
 * technique and the driver's last pass (+236) equals the requested pass. But
 * while batching the driver always finishes with setMaterialInternal(batch
 * material, pass 0), which stores 0 in +236, so any pass other than 0 clones
 * every time, dirty or not.
 *
 * When the clone's parameter block and state bytes still equal the source,
 * a new clone would be byte-identical. The port then does what the driver
 * does after cloning (CMaterial::unsetParametersDirty(pass)), stores the pass
 * in +236 (setMaterialInternal overwrites it right after, on both paths) and
 * lets setMaterial take its own "same material, clean" path, keeping the clone.
 *
 * Layout read from the engine (libgl2jni.so, verified by disassembly):
 *   driver +120 u32 flags, bit 1 = batching; +236 u8 last pass;
 *          +276 batch baker; +280 clone; +284 clone source; +288 u8 pass
 *   material +4 renderer; +8 u8 technique base; +12 u32 dirty mask by
 *          technique; +16 u32; +20 u8; +40 parameter block
 *   renderer +20 parameter block size (render-state block size is 0) */
#define RIO_MATREUSE_MAX_BYTES 65536u

enum { RIO_MATREUSE_NO = 0, RIO_MATREUSE_DIFFERENT = 1, RIO_MATREUSE_EQUAL = 2 };

/* Engine pointers are 32-bit; the host test maps them into an arena. */
#ifndef RIO_MATREUSE_BASE
#define RIO_MATREUSE_BASE ((uintptr_t)0)
#endif
static inline const void *rio_matreuse_at(uint32_t address, unsigned offset) {
    return (const void *)(RIO_MATREUSE_BASE + address + offset);
}
static inline uint32_t rio_matreuse_u32(uint32_t address, unsigned offset) {
    uint32_t v; memcpy(&v, rio_matreuse_at(address, offset), sizeof(v)); return v;
}
static inline unsigned rio_matreuse_u8(uint32_t address, unsigned offset) {
    return *(const uint8_t *)rio_matreuse_at(address, offset);
}

/* Classifies a setMaterial(material, pass) call. technique is
 * material->getTechnique(). RIO_MATREUSE_NO: the driver would not clone again
 * (or it is not safe to judge); DIFFERENT: it would, and the clone is stale;
 * EQUAL: the clone can be kept (caller: unsetParametersDirty(pass), +236 = pass). */
static inline int rio_material_reuse_check(uint32_t driver, uint32_t material, unsigned pass, unsigned technique) {
    if (!driver || !material) return RIO_MATREUSE_NO;
    if (!(rio_matreuse_u32(driver, 120) & 2u) || !rio_matreuse_u32(driver, 276)) return RIO_MATREUSE_NO;
    uint32_t clone = rio_matreuse_u32(driver, 280);
    if (!clone || rio_matreuse_u32(driver, 284) != material) return RIO_MATREUSE_NO;
    pass &= 0xffu;
    if (rio_matreuse_u8(driver, 288) != pass) return RIO_MATREUSE_NO;
    uint32_t dirty = rio_matreuse_u32(material, 12) & (1u << (technique & 31u));
    // Clean with the same last pass: the driver keeps the clone anyway.
    if (!dirty && rio_matreuse_u8(driver, 236) == pass) return RIO_MATREUSE_NO;
    // unsetParametersDirty(pass) clears bit(pass); the driver tests bit(technique).
    if (dirty && (technique & 31u) != pass) return RIO_MATREUSE_NO;
    uint32_t renderer = rio_matreuse_u32(material, 4);
    if (!renderer || rio_matreuse_u32(clone, 4) != renderer) return RIO_MATREUSE_NO;
    uint32_t bytes = rio_matreuse_u32(renderer, 20);
    if (bytes > RIO_MATREUSE_MAX_BYTES) return RIO_MATREUSE_NO;
    if (rio_matreuse_u8(clone, 8) != rio_matreuse_u8(material, 8) ||
        rio_matreuse_u32(clone, 16) != rio_matreuse_u32(material, 16) ||
        rio_matreuse_u8(clone, 20) != rio_matreuse_u8(material, 20))
        return RIO_MATREUSE_DIFFERENT;
    return memcmp(rio_matreuse_at(clone, 40), rio_matreuse_at(material, 40), bytes) ? RIO_MATREUSE_DIFFERENT
                                                                                  : RIO_MATREUSE_EQUAL;
}
#endif
