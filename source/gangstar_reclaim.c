/* The game thread frees unused models on a timer (SceneNodeManager::update ->
 * reclaimGarbage). That needs the lock a loading thread holds for as long as it
 * builds a model, so the game could stand still for 30 ms only to tidy up. When
 * the lock is taken, try again on the next frame instead. */
#ifdef __vita__
#include "reimpl/pthr.h"
#include "utils/logger.h"
#include <so_util/so_util.h>
#include <stdint.h>
#include <string.h>
extern so_module so_mod;

static void (*reclaim)(uintptr_t manager, int force);
static pthread_mutex_t_bionic **mutex_slot;   // glf::Mutex keeps its pthread mutex at +44

static void update(uintptr_t manager, int elapsed) {
    const int period = *(const int *)(manager + 1064);
    int *left = (int *)(manager + 1060);
    if (period <= 0) return;
    *left -= elapsed;
    if (*left >= 0) return;
    if (*mutex_slot) {
        if (pthread_mutex_trylock_soloader(*mutex_slot)) { *left = 0; return; }
        pthread_mutex_unlock_soloader(*mutex_slot);
    }
    *left = period;
    reclaim(manager, 0);
}
void gangstar_reclaim_install(void) {
    static const uint32_t update_code[] = {0xe5902428, 0xe3520000, 0xd12fff1e, 0xe590c424, 0xe061100c, 0xe5801424,
        0xe3510000, 0xa12fff1e, 0xe5802424, 0xe3a01000, 0xea000454};
    static const uint32_t reclaim_code[] = {0xe92d4ff0, 0xe1a0a000, 0xe59f0384, 0xe24dd024, 0xe08f0000, 0xe58d100c};
    uintptr_t at = so_symbol(&so_mod, "_ZN16SceneNodeManager6updateEi"), target = so_symbol(&so_mod, "_ZN16SceneNodeManager14reclaimGarbageEb");
    if (!at || !target || memcmp((void *)at, update_code, sizeof(update_code)) || memcmp((void *)target, reclaim_code, sizeof(reclaim_code))) {
        l_warn("Gangstar: model cleanup not recognised; left to the engine"); return;
    }
    // "ldr r0, [pc, #900]" at +8, "add r0, pc, r0" at +16.
    mutex_slot = (pthread_mutex_t_bionic **)(target + 16 + 8 + *(const uint32_t *)(target + 8 + 8 + 0x384) + 44);
    reclaim = (void *)target;
    hook_addr(at, (uintptr_t)update);
}
#endif
