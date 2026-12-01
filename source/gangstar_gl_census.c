/* Diagnostic GL call census (GANGSTAR_GL_CENSUS): counts every call the game
 * makes through its GL imports, split into frame-thread and other-thread calls,
 * to design a GL worker thread. Each import's GOT slot is pointed at a stub
 * that counts and then jumps to the real function with r0-r3, lr and the stack
 * exactly as the caller left them. Calls the port makes directly are not seen. */
#ifdef GANGSTAR_GL_CENSUS
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <stdint.h>
#include <string.h>

#define CENSUS_SLOTS 256
uint32_t gangstar_census_counts[CENSUS_SLOTS][2];   // [main, other]
uint32_t gangstar_census_targets[CENSUS_SLOTS];
uint32_t gangstar_census_main_tp;
static const char *names[CENSUS_SLOTS];
static unsigned used;
extern char gangstar_census_stubs[];

// 19 ARM instructions (76 bytes) per stub; stub i serves slot i.
__asm__(
    ".arm\n"
    ".align 2\n"
    ".global gangstar_census_stubs\n"
    "gangstar_census_stubs:\n"
    ".set census_i, 0\n"
    ".rept 256\n"
    "sub    sp, sp, #4\n"
    "push   {r0, r1, r2}\n"
    "movw   r0, #:lower16:(gangstar_census_counts + census_i * 8)\n"
    "movt   r0, #:upper16:(gangstar_census_counts + census_i * 8)\n"
    "mrc    p15, 0, r1, c13, c0, 3\n"
    "movw   r2, #:lower16:gangstar_census_main_tp\n"
    "movt   r2, #:upper16:gangstar_census_main_tp\n"
    "ldr    r2, [r2]\n"
    "cmp    r1, r2\n"
    "addne  r0, r0, #4\n"
    "ldr    r1, [r0]\n"
    "add    r1, r1, #1\n"
    "str    r1, [r0]\n"
    "movw   r0, #:lower16:(gangstar_census_targets + census_i * 4)\n"
    "movt   r0, #:upper16:(gangstar_census_targets + census_i * 4)\n"
    "ldr    r0, [r0]\n"
    "str    r0, [sp, #12]\n"
    "pop    {r0, r1, r2}\n"
    "pop    {pc}\n"
    ".set census_i, census_i + 1\n"
    ".endr\n"
    ".thumb\n");
#define STUB_BYTES 76u

static unsigned slot_for(const char *name, uintptr_t target) {
    for (unsigned i = 0; i < used; ++i) if (!strcmp(names[i], name)) return i;
    if (used == CENSUS_SLOTS) return CENSUS_SLOTS;
    names[used] = name;
    gangstar_census_targets[used] = target;
    return used++;
}

// Call on the frame thread after imports are resolved, before the game runs.
void gangstar_gl_census_install(so_module *mod) {
    uint32_t tp;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    gangstar_census_main_tp = tp;
    unsigned patched = 0, skipped = 0;
    for (uint32_t i = 0; i < mod->num_reldyn + mod->num_relplt; ++i) {
        Elf32_Rel *rel = i < mod->num_reldyn ? &mod->reldyn[i] : &mod->relplt[i - mod->num_reldyn];
        int type = ELF32_R_TYPE(rel->r_info);
        if (type != R_ARM_GLOB_DAT && type != R_ARM_JUMP_SLOT) continue;
        Elf32_Sym *sym = &mod->dynsym[ELF32_R_SYM(rel->r_info)];
        if (sym->st_shndx != SHN_UNDEF || !sym->st_name) continue;
        const char *name = mod->dynstr + sym->st_name;
        if (name[0] != 'g' || name[1] != 'l' || name[2] < 'A' || name[2] > 'Z') continue;
        uintptr_t *ptr = (uintptr_t *)(mod->load_addr + rel->r_offset);
        unsigned slot = slot_for(name, *ptr);
        if (slot == CENSUS_SLOTS || gangstar_census_targets[slot] != *ptr) { ++skipped; continue; }
        uintptr_t stub = (uintptr_t)gangstar_census_stubs + slot * STUB_BYTES;
        kuKernelCpuUnrestrictedMemcpy(ptr, &stub, sizeof(stub));
        ++patched;
    }
    l_info("RIO_GL_CENSUS installed functions=%u slots=%u skipped=%u", used, patched, skipped);
}

// Logs every function called since the last report, then resets the counts.
void gangstar_gl_census_report(unsigned frames) {
    for (unsigned i = 0; i < used; ++i) {
        uint32_t main_calls = gangstar_census_counts[i][0], other_calls = gangstar_census_counts[i][1];
        gangstar_census_counts[i][0] = gangstar_census_counts[i][1] = 0;
        if (main_calls || other_calls)
            l_info("RIO_GL_CALLS frames=%u name=%s main=%u other=%u", frames, names[i], (unsigned)main_calls, (unsigned)other_calls);
    }
}
#endif
