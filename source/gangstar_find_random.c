/* GANGSTAR_FIND_RANDOM_THROTTLE: see gangstar_find_random.h. The command's
 * vtable entry for update(int) is redirected; Script::update (and script
 * pacing) call it through that entry. */
#include "gangstar_find_random.h"
#ifdef __vita__
#include "gangstar_wait_perf.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <string.h>
extern so_module so_mod;

static RioFindRandom throttle;
static int (*original_update)(void *, int);
static unsigned scans, skipped, found;

static int h_find_random_update(void *self, int dt) {
    if (!gangstar_wait_is_main()) return original_update(self, dt);
    uint32_t command = (uint32_t)(uintptr_t)self;
    if (rio_find_random_skip(&throttle, command, sceKernelGetProcessTimeWide())) {
        ++skipped;
        return 0;
    }
    int result = original_update(self, dt);
    ++scans;
    found += result != 0;
    rio_find_random_result(&throttle, command, sceKernelGetProcessTimeWide(), result != 0);
    return result;
}

void gangstar_find_random_install(void) {
    uintptr_t update = so_symbol(&so_mod, "_ZN14ScriptCommands16ObjectFindRandom6updateEi");
    uintptr_t vtable = so_symbol(&so_mod, "_ZTVN14ScriptCommands16ObjectFindRandomE");
    // update(int) is the fourth virtual: vtable + 8 (offset-to-top, typeinfo) + 3 * 4.
    uintptr_t entry = vtable + 20;
    static const uint32_t head[] = {0xe92d4ff0, 0xe59f637c, 0xe59f237c, 0xe24dd03c};
    if (!update || !vtable || *(const uint32_t *)entry != update || memcmp((void *)update, head, sizeof(head))) {
        l_warn("Gangstar: ObjectFindRandom layout not recognised; scans left every frame");
        return;
    }
    original_update = (int (*)(void *, int))update;
    uintptr_t wrapper = (uintptr_t)h_find_random_update;
    kuKernelCpuUnrestrictedMemcpy((void *)entry, &wrapper, sizeof(wrapper));
    kuKernelFlushCaches((void *)entry, sizeof(wrapper));
    l_info("Gangstar: ObjectFindRandom empty scans retried every %u ms", RIO_FIND_RANDOM_RETRY_US / 1000u);
}

void gangstar_find_random_report(void) {
    l_info("RIO_FIND_RANDOM scans=%u skipped=%u found=%u", scans, skipped, found);
    scans = skipped = found = 0;
}
#endif
