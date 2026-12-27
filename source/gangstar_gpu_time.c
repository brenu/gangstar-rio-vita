/* Diagnostic (GANGSTAR_GPU_TIME): how long the graphics chip needs for a frame.
 * The chip writes a scene's number once when it has finished its shapes (the
 * vertex half) and once when it has finished its pixels. A thread watches both.
 * Each half was busy with a scene from when it could start until then. */
#ifdef GANGSTAR_GPU_TIME
#include "gangstar_gpu_time.h"
#include "utils/logger.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <stdatomic.h>
#include <string.h>
#define SCENES 64u
#define LOOK_US 100u
#define KINDS 8u
static struct { uint32_t handed, shapes_done; uint16_t width, height; } scene[SCENES];
static _Atomic uint32_t newest;
static const volatile unsigned *finished;       // [0] pixels, [1] shapes
typedef struct { uint32_t scenes, shapes_us, pixels_us, longest; uint16_t width, height; } Kind;
static Kind kinds[2][KINDS];                    // the watcher fills one half, the report reads the other
static _Atomic unsigned filling;
static uint32_t since(uint32_t now, uint32_t a, uint32_t b) { const uint32_t from = (int32_t)(a - b) > 0 ? a : b; return (int32_t)(now - from) > 0 ? now - from : 0; }
static int watch(SceSize n, void *p) {
    (void)n; (void)p;
    uint32_t shapes = atomic_load(&newest), pixels = shapes, shapes_end = 0, pixels_end = 0;
    for (;;) {
        sceKernelDelayThread(LOOK_US);
        const uint32_t pixels_done = finished[0], shapes_done = finished[1], now = sceKernelGetProcessTimeLow();
        if (atomic_load(&newest) - pixels >= SCENES) { shapes = pixels = atomic_load(&newest) + 1; continue; }   // fell behind: start over
        for (; (int32_t)(shapes_done - shapes) >= 0; ++shapes) scene[shapes % SCENES].shapes_done = now;
        for (; (int32_t)(pixels_done - pixels) >= 0 && (int32_t)(shapes - pixels) > 0; ++pixels) {
            const typeof(scene[0]) *s = &scene[pixels % SCENES];
            Kind *k = kinds[atomic_load(&filling)]; unsigned i = 0;
            while (i < KINDS - 1 && k[i].scenes && (k[i].width != s->width || k[i].height != s->height)) ++i;
            const uint32_t us = since(now, s->shapes_done, pixels_end);
            k[i].width = s->width; k[i].height = s->height; ++k[i].scenes;
            k[i].shapes_us += since(s->shapes_done, s->handed, shapes_end); k[i].pixels_us += us;
            if (us > k[i].longest) k[i].longest = us;
            shapes_end = s->shapes_done; pixels_end = now;
        }
    }
    return 0;
}
// vitaGL, right after it has ended a scene.
void gangstar_scene_handed(uint32_t number, const volatile unsigned *where, unsigned width, unsigned height) {
    typeof(scene[0]) *s = &scene[number % SCENES];
    s->handed = sceKernelGetProcessTimeLow(); s->width = (uint16_t)width; s->height = (uint16_t)height;
    atomic_store(&newest, number);
    if (finished) return;
    finished = where;
    // Above the game's threads, but awake for only a moment each time.
    const SceUID id = sceKernelCreateThread("gangstar_gpu_time", watch, 100, 0x2000, 0, SCE_KERNEL_CPU_MASK_USER_0, NULL);
    if (id >= 0) sceKernelStartThread(id, 0, NULL);
}
void gangstar_gpu_time_report(const char *name, unsigned frames) {
    if (!frames) return;
    const unsigned half = atomic_fetch_xor(&filling, 1u);
    sceKernelDelayThread(300);                  // the watcher may still be adding to it
    for (unsigned i = 0; i < KINDS && kinds[half][i].scenes; ++i) { const Kind *k = &kinds[half][i];
        l_warn("RIO_GPU_TIME %s %ux%u scenes_x100=%u shapes_us=%u pixels_us=%u longest=%u", name, k->width, k->height, k->scenes * 100 / frames, k->shapes_us / frames, k->pixels_us / frames, k->longest); }
    memset(kinds[half], 0, sizeof(kinds[half]));
    static int told;
    if (!told++) l_warn("RIO_GPU_CLOCK processor=%d bus=%d chip=%d crossbar=%d", scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
}
#endif
