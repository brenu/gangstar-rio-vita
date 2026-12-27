/* CResFileManager::get(name) keeps the model list locked for writing while it
 * reads and builds a model that is not loaded yet. When a loading thread does
 * that, the game thread waits for the memory card even if it only wants a model
 * that is already there. The loading threads now bring the file into the archive
 * cache just before they take the lock and hand the open file over, since opening
 * it costs as much as reading it. Building the model stays locked: that is the
 * engine's own code and it uses global state. */
#ifdef __vita__
#include "gangstar_model_preread.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <string.h>
extern so_module so_mod;
int gangstar_archive_frame_thread(void);
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
#define TIMED 1
#else
#define TIMED 0
#endif

#define GET 0x7bdb98u
#define READ_LOCK_CALL 0x7bdc18u
#define WRITE_LOCK_CALL 0x7bdcb0u
#define OPEN_CALL 0x7bdd40u
#define UNLOCK_FAILED_CALL 0x7bdcfcu
#define UNLOCK_LOADED_CALL 0x7bde1cu
#define READ_LOCK 0x904218u
#define WRITE_LOCK 0x904298u
#define WRITE_UNLOCK 0x904494u
#define RELEASE 0x389574u

static int (*read_lock)(uintptr_t, unsigned), (*write_lock)(uintptr_t, unsigned), (*write_unlock)(uintptr_t);
static void (*release)(uintptr_t);

#if TIMED
static uint64_t held; static unsigned prepared; static char held_path[100];   // written while holding the lock
static unsigned open_us;   // rough: two loading threads can mix them up
#endif
static int unlock(uintptr_t lock);
static void *slot(uintptr_t object, unsigned offset) { return *(void **)(*(uintptr_t *)object + offset); }
#ifdef GANGSTAR_MODEL_PREREAD
static uintptr_t ready;   // the file opened ahead; only touched while holding the lock
static uintptr_t preread(uintptr_t manager, const char *path) {
    const uintptr_t files = *(uintptr_t *)(*(uintptr_t *)(manager + 32) + 44);
    uintptr_t file = 0;
#if TIMED
    const uint64_t began = sceKernelGetProcessTimeWide();
#endif
    ((void (*)(uintptr_t *, uintptr_t, const char *))slot(files, 12))(&file, files, path);   // createAndOpenFile
    if (!file) return 0;
#if TIMED
    open_us = (unsigned)(sceKernelGetProcessTimeWide() - began);
#endif
    const long size = ((long (*)(uintptr_t))slot(file, 32))(file);
    long at; char byte;
    if (size <= RIO_PREREAD_MAX)
        for (unsigned n = 0; (at = rio_preread_position(n, size)) >= 0; ++n) {
            ((int (*)(uintptr_t, long, int))slot(file, 24))(file, at, 0);
            if (((int (*)(uintptr_t, void *, unsigned))slot(file, 12))(file, &byte, 1) != 1) break;
        }
    ((int (*)(uintptr_t, long, int))slot(file, 24))(file, 0, 0);
    return file;
}
// Stands in for files->createAndOpenFile(path) inside the lock.
static void open_file(uintptr_t *out, uintptr_t files, const char *path) {
    if (ready) { *out = ready; ready = 0; return; }   // with its reference
    ((void (*)(uintptr_t *, uintptr_t, const char *))slot(files, 12))(out, files, path);
}
// Another thread loaded the model meanwhile: the file was not needed.
static int unlock_unused(uintptr_t lock) {
    const uintptr_t file = ready; ready = 0;
    const int result = unlock(lock);
    if (file) release(file);
    return result;
}
#endif
__attribute__((used)) int gangstar_model_write_lock(uintptr_t lock, uintptr_t manager, const char *path) {
    const int background = !gangstar_archive_frame_thread();
#if TIMED
    const uint64_t began = sceKernelGetProcessTimeWide();
#endif
#ifdef GANGSTAR_MODEL_PREREAD
    const uintptr_t file = background ? preread(manager, path) : 0;
#endif
#if TIMED
    const unsigned took = (unsigned)(sceKernelGetProcessTimeWide() - began);
#endif
    const int locked = write_lock(lock, 0);
#ifdef GANGSTAR_MODEL_PREREAD
    ready = file;
#endif
#if TIMED
    if (background && !held) { held = sceKernelGetProcessTimeWide(); prepared = took; strncpy(held_path, path, sizeof(held_path) - 1); }
#endif
    (void)background; (void)manager; (void)path;
    return locked;
}
// At the call: r0 = lock, r4 = manager, [sp, #60] = the full path.
__attribute__((naked, target("arm"))) static void write_lock_thunk(void) {
    __asm__ volatile("mov r1, r4\n ldr r2, [sp, #60]\n ldr ip, =gangstar_model_write_lock\n bx ip\n .ltorg\n");
}
static int unlock(uintptr_t lock) {
#if TIMED
    if (held && !gangstar_archive_frame_thread()) {
        const unsigned us = (unsigned)(sceKernelGetProcessTimeWide() - held), before = prepared, open = open_us; char path[100];
        held = 0; memcpy(path, held_path, sizeof(path));
        const int result = write_unlock(lock);
        l_warn("RIO_MODEL_HOLD us=%u before=%u open=%u path=%s", us, before, open, path);
        return result;
    }
#endif
    return write_unlock(lock);
}
#if TIMED
static int timed_read_lock(uintptr_t lock, unsigned timeout) {
    if (!gangstar_archive_frame_thread()) return read_lock(lock, timeout);
    const uint64_t began = sceKernelGetProcessTimeWide();
    const int result = read_lock(lock, timeout);
    const unsigned us = (unsigned)(sceKernelGetProcessTimeWide() - began);
    if (us >= 500) l_warn("RIO_MODEL_WAIT us=%u", us);
    return result;
}
#endif

// Point one "bl" of the engine at `target`, through a jump placed next to the engine.
static int redirect(uint32_t call, uintptr_t target) {
    uintptr_t stub = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    const uintptr_t at = so_mod.text_base + call;
    const uint32_t jump[2] = {0xe51ff004u, (uint32_t)target};   // ldr pc, [pc, #-4]
    const int32_t distance = (int32_t)(stub - (at + 8));
    if (stub + sizeof(jump) > so_mod.patch_base + so_mod.patch_size || distance < -0x2000000 || distance >= 0x2000000) return 0;
    const uint32_t branch = 0xeb000000u | (((uint32_t)distance >> 2) & 0xffffffu);
    so_mod.patch_head = stub + sizeof(jump);
    kuKernelCpuUnrestrictedMemcpy((void *)stub, jump, sizeof(jump));
    kuKernelFlushCaches((void *)stub, sizeof(jump));
    kuKernelCpuUnrestrictedMemcpy((void *)at, &branch, sizeof(branch));
    kuKernelFlushCaches((void *)at, sizeof(branch));
    return 1;
}
void gangstar_model_preread_install(void) {
    static const struct { uint32_t at, word; } expected[] = {
        {GET, 0xe92d4ff0}, {WRITE_LOCK_CALL - 4, 0xe58d8030}, {WRITE_LOCK_CALL, 0xeb051978},
        {WRITE_LOCK_CALL + 4, 0xe59d203c}, {WRITE_LOCK_CALL + 12, 0xe1a01004},
        {OPEN_CALL, 0xe1a0e00f}, {OPEN_CALL + 4, 0xe593f00c}, {UNLOCK_FAILED_CALL, 0xeb0519e4}, {UNLOCK_LOADED_CALL, 0xeb05199c}};
    for (unsigned i = 0; i < sizeof(expected) / sizeof(*expected); ++i)
        if (memcmp((void *)(so_mod.text_base + expected[i].at), &expected[i].word, 4)) {
            l_warn("Gangstar: model loader not recognised; left to the engine"); return;
        }
    read_lock = (void *)(so_mod.text_base + READ_LOCK); write_lock = (void *)(so_mod.text_base + WRITE_LOCK);
    write_unlock = (void *)(so_mod.text_base + WRITE_UNLOCK); release = (void *)(so_mod.text_base + RELEASE);
    int ok = 1;
#ifdef GANGSTAR_MODEL_PREREAD
    // First the places that take the file over or drop it, then the one that opens it.
    // "mov lr, pc; ldr pc, [r3, #12]" becomes "bl open_file; nop".
    static const uint32_t nop = 0xe1a00000u;
    ok = redirect(UNLOCK_FAILED_CALL, (uintptr_t)unlock_unused) && redirect(OPEN_CALL, (uintptr_t)open_file);
    if (ok) {
        kuKernelCpuUnrestrictedMemcpy((void *)(so_mod.text_base + OPEN_CALL + 4), &nop, 4);
        kuKernelFlushCaches((void *)(so_mod.text_base + OPEN_CALL + 4), 4);
    }
#elif TIMED
    ok = redirect(UNLOCK_FAILED_CALL, (uintptr_t)unlock);
#endif
    ok = ok && redirect(WRITE_LOCK_CALL, (uintptr_t)write_lock_thunk);
#if TIMED
    ok = ok && redirect(READ_LOCK_CALL, (uintptr_t)timed_read_lock) && redirect(UNLOCK_LOADED_CALL, (uintptr_t)unlock);
#endif
    if (!ok) l_warn("Gangstar: no room to redirect the model loader");
}
#endif
