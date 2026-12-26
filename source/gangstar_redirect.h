#ifndef GANGSTAR_REDIRECT_H
#define GANGSTAR_REDIRECT_H
#include "gangstar_startup_trampoline.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <stdint.h>
extern so_module so_mod;
/* Replaces one instruction inside an engine function with a branch to a jump
 * placed next to the library. `link` also sets lr, to stand in for a call. */
static inline int gangstar_redirect(uint32_t offset, uint32_t expected, const void *to, int link) {
    const uintptr_t at = so_mod.text_base + offset, veneer = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    const int32_t distance = (int32_t)(veneer - (at + 8));
    if (*(const uint32_t *)at != expected || veneer + 8 > so_mod.patch_base + so_mod.patch_size ||
        distance >= 0x2000000 || distance < -0x2000000) return 0;
    const uint32_t jump[2] = {0xe51ff004u, (uint32_t)(uintptr_t)to};
    const uint32_t branch = (link ? 0xeb000000u : 0xea000000u) | ((uint32_t)(distance >> 2) & 0xffffffu);
    so_mod.patch_head = veneer + 8;
    kuKernelCpuUnrestrictedMemcpy((void *)veneer, jump, sizeof(jump)); kuKernelFlushCaches((void *)veneer, sizeof(jump));
    kuKernelCpuUnrestrictedMemcpy((void *)at, &branch, 4); kuKernelFlushCaches((void *)at, 4);
    return 1;
}
/* Sends an engine function to `to`, returning the address that still runs the
 * original (0 if it was not recognised, and left alone). */
__attribute__((unused)) static uintptr_t gangstar_wrap(uint32_t offset, uint32_t first, const void *to) {
    const uint32_t address = so_mod.text_base + offset, target = (so_mod.patch_head + 3) & ~3u;
    const uint32_t words[2] = {((const uint32_t *)address)[0], ((const uint32_t *)address)[1]}, literals[2] = {0, 0};
    uint32_t code[6];
    if (words[0] != first || !rio_startup_trampoline(code, address, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) return 0;
    so_mod.patch_head = target + sizeof(code);
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code)); kuKernelFlushCaches((void *)target, sizeof(code));
    hook_addr(address, (uintptr_t)to);
    return target;
}
#endif
