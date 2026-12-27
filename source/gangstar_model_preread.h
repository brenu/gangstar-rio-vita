#ifndef GANGSTAR_MODEL_PREREAD_H
#define GANGSTAR_MODEL_PREREAD_H
#include "gangstar_archive_cache.h"
// Larger files are cinematics and the city itself: reading those ahead would flush the cache.
#define RIO_PREREAD_MAX (2L * 1024 * 1024)
/* Where to read a file so that every cache block it covers gets loaded, wherever
 * it starts inside the archive: once per block length, and its last byte.
 * Returns the position of read number `n`, or -1 when there are no more. */
static inline long rio_preread_position(unsigned n, long size) {
    if (size <= 0) return -1;
    const long at = (long)n * RIO_CACHE_BLOCK_SIZE;
    if (at < size - 1) return at;
    return at - (size - 1) < RIO_CACHE_BLOCK_SIZE ? size - 1 : -1;
}
#endif
