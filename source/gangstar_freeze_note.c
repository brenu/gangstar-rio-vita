/* No frame for 15 s means the game is stuck (loading takes under 10). Notes
 * what every thread is doing then, in ux0:data/gangstarrio/freeze.txt, with the
 * stacks of the ones that matter next to it. Costs one wake-up a second. */
#if defined(GANGSTAR_RELEASE_PERF_LOG) && defined(__vita__)
#include "utils/logger.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
extern so_module so_mod;
#define FOLDER "ux0:data/gangstarrio/"
#define THREADS 72
static atomic_uint frames_seen;
static SceUID ids[THREADS]; static unsigned count;
static uint64_t clocks[THREADS];
unsigned gangstar_thread_census_ids(SceUID *out, unsigned room);

static void add(SceUID id) { for (unsigned i = 0; i < count; ++i) if (ids[i] == id) return; if (id > 0 && count < THREADS) ids[count++] = id; }
static void write_line(SceUID out, const char *line, int n) { if (n > 0) sceIoWrite(out, line, (SceSize)n); }
static void note(SceUID out, unsigned i) {
    static char line[512]; SceKernelThreadInfo info = {.size = sizeof(info)};
    if (sceKernelGetThreadInfo(ids[i], &info) < 0) return;
    int n = snprintf(line, sizeof(line), "%s id=%x status=%x wait=%x on=%x prio=%d cpu=%d ran_us=%u stack=%x+%x", info.name, (unsigned)ids[i], (unsigned)info.status,
        (unsigned)info.waitType, (unsigned)info.waitId, info.currentPriority, info.lastExecutedCpuId, (unsigned)(info.runClocks - clocks[i]), (unsigned)(uintptr_t)info.stack, (unsigned)info.stackSize);
    SceKernelMutexInfo mutex = {.size = sizeof(mutex)}; SceKernelSemaInfo sema = {.size = sizeof(sema)};
    if (sceKernelGetMutexInfo(info.waitId, &mutex) >= 0)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " mutex=%s owner=%x waiting=%u", mutex.name, (unsigned)mutex.currentOwnerId, (unsigned)mutex.numWaitThreads);
    else if (sceKernelGetSemaInfo(info.waitId, &sema) >= 0)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " sema=%s count=%d waiting=%u", sema.name, sema.currentCount, (unsigned)sema.numWaitThreads);
    line[n++] = '\n'; write_line(out, line, n); sceIoSyncByFd(out, 0);
    // The end in use: the game thread has 8 MB, nearly all of it never touched.
    const SceSize keep = info.stackSize > 512 * 1024 ? 512 * 1024 : info.stackSize;
    snprintf(line, sizeof(line), FOLDER "freeze-%x.bin", (unsigned)ids[i]);
    const SceUID f = sceIoOpen(line, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (f >= 0) { sceIoWrite(f, (const char *)info.stack + info.stackSize - keep, keep); sceIoClose(f); }
}
static SceUID game_thread;
/* A crash: where, on which thread, and the end of its stack, in crash.txt and
 * crash.bin. Then the system gets the crash as it would have. */
#include <kubridge.h>
static KuKernelAbortHandler system_handler;
static atomic_flag crashed = ATOMIC_FLAG_INIT;
static void crash_note(KuKernelAbortContext *c) {
    if (!atomic_flag_test_and_set(&crashed)) {
        static char line[700]; static SceKernelThreadInfo info; info.size = sizeof(info);
        const SceUID id = sceKernelGetThreadId(); const int known = sceKernelGetThreadInfo(id, &info);
        const SceUID out = sceIoOpen(FOLDER "crash.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (out >= 0) {
            write_line(out, line, snprintf(line, sizeof(line), "frames=%u game_code=%x loader_code=%x\n%s id=%x cpu=%d stack=%x+%x\n"
                "type=%x fsr=%x far=%x pc=%x lr=%x sp=%x spsr=%x\nr0-r12 %x %x %x %x %x %x %x %x %x %x %x %x %x\n",
                atomic_load(&frames_seen), (unsigned)so_mod.text_base, (unsigned)(uintptr_t)crash_note, known < 0 ? "?" : info.name, (unsigned)id, info.lastExecutedCpuId,
                (unsigned)(uintptr_t)info.stack, (unsigned)info.stackSize, (unsigned)c->abortType, (unsigned)c->FSR, (unsigned)c->FAR, (unsigned)c->pc, (unsigned)c->lr,
                (unsigned)c->sp, (unsigned)c->SPSR, (unsigned)c->r0, (unsigned)c->r1, (unsigned)c->r2, (unsigned)c->r3, (unsigned)c->r4, (unsigned)c->r5, (unsigned)c->r6,
                (unsigned)c->r7, (unsigned)c->r8, (unsigned)c->r9, (unsigned)c->r10, (unsigned)c->r11, (unsigned)c->r12));
            sceIoSyncByFd(out, 0); sceIoClose(out);
        }
        const uintptr_t low = (uintptr_t)info.stack, high = low + info.stackSize;
        if (known >= 0 && c->sp >= low && c->sp < high) {
            const SceUID f = sceIoOpen(FOLDER "crash.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
            if (f >= 0) { sceIoWrite(f, (const void *)(uintptr_t)c->sp, high - c->sp > 0x10000 ? 0x10000 : (SceSize)(high - c->sp)); sceIoSyncByFd(f, 0); sceIoClose(f); }
        }
#ifdef GANGSTAR_HEAP_CHECK
        { void gangstar_heap_check_crash(void); gangstar_heap_check_crash(); }
#endif
    }
    if (system_handler) system_handler(c);
    else kuKernelReleaseAbortHandler();   // back at the same instruction, it crashes for the system
}
#if defined(GANGSTAR_FUNC_TIMING) || defined(GANGSTAR_TEST_SPOT)
/* Diagnostic builds: from the world load on, 25 s of one line per 100 ms, each
 * synced to the card, so the last line shows the moment everything stopped. */
#ifdef GANGSTAR_FUNC_TIMING
unsigned gangstar_func_timing_place(const char **name);
#else
static unsigned gangstar_func_timing_place(const char **name) { *name = "untimed"; return 0; }
#endif
static int follow(SceSize size, void *p) {
    (void)size; (void)p;
    for (unsigned last = 0, same = 0; same < 30;) {
        sceKernelDelayThread(100000);
        const unsigned now = atomic_load(&frames_seen);
        same = now > 300 && now == last ? same + 1 : 0; last = now;
    }
    const SceUID out = sceIoOpen(FOLDER "freeze-trace.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    static char line[1400]; static SceUID all[64]; static uint64_t before[64];
    for (unsigned i = 0; i < 250; ++i) {
        const char *name = "-"; const unsigned end = gangstar_func_timing_place(&name);
        SceKernelThreadInfo g = {.size = sizeof(g)}; sceKernelGetThreadInfo(game_thread, &g);
        int n = snprintf(line, sizeof(line), "%u ms=%u frame=%u game=%x/%x/%x at=%s:%s |", i, (unsigned)(sceKernelGetProcessTimeWide() / 1000), atomic_load(&frames_seen),
            (unsigned)g.status, (unsigned)g.waitType, (unsigned)g.waitId, name, end ? "end" : "start");
        const unsigned count_all = gangstar_thread_census_ids(all, 64);
        for (unsigned k = 0; k < count_all && n < (int)sizeof(line) - 80; ++k) {   // the engine's threads: who ran, who is gone
            SceKernelThreadInfo info = {.size = sizeof(info)};
            if (sceKernelGetThreadInfo(all[k], &info) < 0) { n += snprintf(line + n, sizeof(line) - (size_t)n, " %u:gone", k); continue; }
            const unsigned ran = (unsigned)(info.runClocks - before[k]); before[k] = info.runClocks;
            if (ran > 1000) n += snprintf(line + n, sizeof(line) - (size_t)n, " %u:%x/%x ran=%u", k, (unsigned)info.status, (unsigned)info.waitType, ran);
        }
        line[n++] = '\n'; write_line(out, line, n); sceIoSyncByFd(out, 0);
        sceKernelDelayThread(100000);
    }
    sceIoClose(out);
    return 0;
}
#endif
static int watch(SceSize size, void *p) {
    (void)size; (void)p;
    for (unsigned last = 0, still = 0;;) {
        sceKernelDelayThread(1000000);
        const unsigned now = atomic_load(&frames_seen);
        still = now && now == last ? still + 1 : 0; last = now;
        if (still == 5) {   // a first sign of life: if the full notes never follow, this thread got stuck too
            const SceUID early = sceIoOpen(FOLDER "freeze-early.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
            if (early >= 0) {
                static char head[200]; SceKernelThreadInfo info = {.size = sizeof(info)}; const int known = sceKernelGetThreadInfo(game_thread, &info);
                write_line(early, head, snprintf(head, sizeof(head), "frames=%u game: known=%x status=%x wait=%x on=%x cpu=%d game_code=%x\n", now, (unsigned)known, (unsigned)info.status,
                    (unsigned)info.waitType, (unsigned)info.waitId, info.lastExecutedCpuId, (unsigned)so_mod.text_base));
                sceIoClose(early);
            }
        }
        if (still != 15) continue;
        add(game_thread);
#ifdef GANGSTAR_GL_QUEUE
        int gangstar_glq_thread(void); add(gangstar_glq_thread());
#endif
        { extern SceUID gangstar_fork_threads[2]; add(gangstar_fork_threads[0]); add(gangstar_fork_threads[1]); }
        SceUID more[64]; const unsigned n = gangstar_thread_census_ids(more, 64);
        for (unsigned i = 0; i < n; ++i) add(more[i]);
        for (unsigned i = 0; i < count; ++i) { SceKernelThreadInfo info = {.size = sizeof(info)}; clocks[i] = sceKernelGetThreadInfo(ids[i], &info) < 0 ? 0 : info.runClocks; }
        sceKernelDelayThread(1000000);
        const SceUID out = sceIoOpen(FOLDER "freeze.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (out < 0) continue;
        static char line[300];
        write_line(out, line, snprintf(line, sizeof(line), "frames=%u game_code=%x loader_code=%x\n", now, (unsigned)so_mod.text_base, (unsigned)(uintptr_t)watch));
#ifdef GANGSTAR_GL_QUEUE
        void gangstar_glq_state(uint32_t *); uint32_t q[5]; gangstar_glq_state(q);
        write_line(out, line, snprintf(line, sizeof(line), "queue recorded=%u written=%u consumed=%u sleeping=%u frames_waiting=%d\n", (unsigned)q[0], (unsigned)q[1], (unsigned)q[2], (unsigned)q[3], (int)q[4]));
#endif
        for (unsigned i = 0; i < count; ++i) note(out, i);
        sceIoClose(out);
    }
    return 0;
}
// Once a frame, from the game thread.
void gangstar_freeze_note_frame(void) {
    if (atomic_fetch_add_explicit(&frames_seen, 1, memory_order_relaxed)) return;
    game_thread = sceKernelGetThreadId();
    { const int r = kuKernelRegisterAbortHandler(crash_note, &system_handler, NULL); if (r < 0) l_warn("RIO_CRASH_NOTE not running 0x%x", (unsigned)r); }
#if defined(GANGSTAR_FUNC_TIMING) || defined(GANGSTAR_TEST_SPOT)
    { const SceUID f = sceKernelCreateThread("gangstar_follow", follow, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_ALL, NULL); if (f >= 0) sceKernelStartThread(f, 0, NULL); }
#endif
    const SceUID id = sceKernelCreateThread("gangstar_freeze", watch, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_ALL, NULL);
    if (id < 0 || sceKernelStartThread(id, 0, NULL) < 0) l_warn("RIO_FREEZE_NOTE not running 0x%x", (unsigned)id);
}
#endif
