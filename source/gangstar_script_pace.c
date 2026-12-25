/* Script pacing (GANGSTAR_SCRIPT_PACING): spread a burst of script commands
 * over several frames. Script::update runs commands back to back until one
 * is still running. A mission start spawns its soldiers, vehicles and props
 * that way, each spawn costing 25-39 ms on the Vita, so one frame took 50-65 ms.
 *
 * Once the scripts have used RIO_SCRIPT_PACE_BUDGET_US in a frame, the next
 * command update is answered "still running" without calling it, and the
 * script carries on from that command on the following frame. Order is kept;
 * the same command is never held two frames in a row, so a script always
 * progresses. Only the call site in Script::update is redirected, and only
 * while ScriptManager::update is the caller (see rio_script_pace_caller). */
#include "gangstar_script_pace.h"
#ifdef __vita__
#include "gangstar_wait_perf.h"
#include "utils/logger.h"
#include "gangstar_startup_trampoline.h"
#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <string.h>
extern so_module so_mod;

static RioScriptPace pace;
unsigned gangstar_script_pace_deferred;
static unsigned frame_id;

void gangstar_script_pace_frame(unsigned frame) { frame_id = frame; }

static uintptr_t manager_update;      // ScriptManager::update
static uint32_t manager_size;
static uintptr_t original_script_update;
static int paced_call;                // main thread: the innermost Script::update came from ScriptManager::update

typedef uint32_t (*ScriptUpdateFn)(void *, int32_t);
// Script::update(this, int dt) entry: note whether this call may be paced.
__attribute__((noinline)) static uint32_t script_update(void *self, int32_t dt, uintptr_t ret) {
    if (!gangstar_wait_is_main()) return ((ScriptUpdateFn)original_script_update)(self, dt);
    int outer = paced_call;
    paced_call = rio_script_pace_caller(ret, manager_update, manager_size);
    uint32_t result = ((ScriptUpdateFn)original_script_update)(self, dt);
    paced_call = outer;
    return result;
}
static uint32_t h_script_update(void *self, int32_t dt) {
    return script_update(self, dt, (uintptr_t)__builtin_return_address(0));
}

int gangstar_script_pace_defer(uint32_t command) {
    if (!paced_call || !gangstar_wait_is_main()) return 0;
    int defer = rio_script_pace_check(&pace, frame_id, command, sceKernelGetProcessTimeWide());
    gangstar_script_pace_deferred += (unsigned)defer;
    return defer;
}

uintptr_t gangstar_script_pace_resume;
/* Replaces ELF 48331c-483320 in Script::update, "mov lr, pc; ldr pc, [r3, #12]":
 * the active command's update(dt), r0 = command, r1 = dt, r3 = its vtable.
 * Resumes at ELF 483324 ("cmp r0, #0") with the update's result in r0. */
__attribute__((naked, target("arm"))) void gangstar_script_pace_thunk(void) {
    __asm__ volatile(
        "push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     gangstar_script_pace_defer\n"
        "cmp    r0, #0\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "movne  r0, #0\n"
        "bne    1f\n"
        "ldr    ip, [r3, #12]\n"
        "blx    ip\n"
        "1:\n"
        "ldr    ip, =gangstar_script_pace_resume\n"
        "ldr    pc, [ip]\n"
        ".ltorg\n");
}

void gangstar_script_pace_install(void) {
    // Engine bytes of Script::update around the command call (ELF 483304-483328).
    static const uint32_t expected[] = {0xe5942008, 0xe1a01006, 0xe5943014, 0xe7933102, 0xe1a00003, 0xe5933000,
        0xe1a0e00f, 0xe593f00c, 0xe3500000, 0x0affffb1};
    uintptr_t update = so_symbol(&so_mod, "_ZN6Script6updateEi");
    if (!update || memcmp((void *)(update + 0x138), expected, sizeof(expected))) {
        l_warn("Gangstar: Script::update not recognised; script pacing off");
        return;
    }
    // The script runner, whose Script::update calls are the only ones paced.
    static const char manager_symbol[] = "_ZN13ScriptManager6updateEi";
    uintptr_t manager = so_symbol(&so_mod, manager_symbol);
    static const uint32_t entry[2] = {0xe92d41f0, 0xe1a04000};   // push {r4-r8,lr}; mov r4, r0
    uint32_t size = 0;
    for (uint32_t i = 0; manager && i < so_mod.num_dynsym; ++i)
        if (so_mod.dynsym[i].st_shndx != SHN_UNDEF && !strcmp(so_mod.dynstr + so_mod.dynsym[i].st_name, manager_symbol)) {
            size = so_mod.dynsym[i].st_size; break;
        }
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)update, 8);
    if (!manager || !size) {
        l_warn("Gangstar: ScriptManager::update not found; script pacing off");
        return;
    }
    if (words[0] == 0xe51ff004) {
        original_script_update = words[1];   // already hooked (the diagnostic script trace): call its hook
    } else {
        uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
        if (memcmp(words, entry, sizeof(entry)) || !rio_startup_trampoline(code, update, words, literals) ||
            target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) {
            l_warn("Gangstar: Script::update entry not recognised; script pacing off");
            return;
        }
        so_mod.patch_head = target + sizeof(code);
        kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
        kuKernelFlushCaches((void *)target, sizeof(code));
        original_script_update = target;
    }
    manager_update = manager; manager_size = size;
    hook_addr(update, (uintptr_t)h_script_update);
    gangstar_script_pace_resume = update + 0x158;
    hook_addr(update + 0x150, (uintptr_t)gangstar_script_pace_thunk);
    l_info("Gangstar: script pacing on (budget %u us)", (unsigned)RIO_SCRIPT_PACE_BUDGET_US);
}
#endif
