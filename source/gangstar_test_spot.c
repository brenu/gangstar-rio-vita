/* Test builds only (GANGSTAR_TEST_SPOT): after Continue, put the player back at
 * the exact saved position. The game itself loads that position and then moves
 * the player to a nearby respawn point, so the same slow spot cannot otherwise
 * be measured twice. ux0:data/gangstarrio/spot.cfg can hold
 *   "dx dy dz yaw_degrees camera_distance camera_height turn circle"
 * (turn: keep turning, degrees a second; circle: and move round one this wide, cm;
 *  a negative circle keeps the camera facing yaw_degrees while moving round it)
 * (a ninth value of 1: dx dy dz are a place on the map, not a distance from the save)
 * (a tenth value goes to gangstar_test_switch: 1 = the change under test is off)
 * and is read again every second, so a view can be tuned from the PC. While
 * ux0:data/gangstarrio/shot.req exists, the picture on screen is saved once as
 * shot.raw (then the request is deleted): the game is not paused by that. */
#if defined(GANGSTAR_TEST_SPOT) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <math.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern so_module so_mod;
#define RESPAWN 0x4b4938u
#define PLAYER 0x101fb68u           // Player::s_player
#define CAMERA_INSTANCE 0x50153cu   // CameraManager::getInstance()
#define CAMERA_ABOVE 0xe87ff4u      // GOT entry: how far FollowCamera::update keeps the camera above that point
#define LOOK_AT_HEIGHT 179.0f       // that point, above the player's feet
#define SPOT_FILE "ux0:data/gangstarrio/spot.cfg"

typedef struct { float x, y, z; } V3;
static uintptr_t (*respawn)(uintptr_t, uintptr_t, uintptr_t);
static V3 saved; static int have_saved;
static unsigned playing, hold;
static float cfg[10] = {0, 0, 50, 0, 450, 180, 0, 0, 0, 0};
int gangstar_test_switch;
static void lock_standoff(void);
static void card_speed(void);
void gangstar_stdio_lock_test(void);
static float turned; static uint64_t before;

static void *slot(uintptr_t object, unsigned offset) { return *(void **)(*(uintptr_t *)object + offset); }
static V3 vector_from(uintptr_t object, unsigned offset) {
    V3 v; ((void (*)(V3 *, uintptr_t))slot(object, offset))(&v, object); return v;
}
static uintptr_t on_respawn(uintptr_t self, uintptr_t where, uintptr_t flag) {
    if (!have_saved && self) {
        saved = vector_from(self, 0x6c); have_saved = 1;   // Character::GetPosition
        l_warn("RIO_TEST_SPOT saved=%d,%d,%d", (int)saved.x, (int)saved.y, (int)saved.z);
    }
    return respawn(self, where, flag);
}

// Read by a thread of its own: opening the file can take 40 ms while the card is busy,
// which would show up as a stutter of the game.
#include <psp2/kernel/threadmgr.h>
#include <unistd.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdatomic.h>
#include <pthread.h>
static float read_values[10]; static atomic_int have_values;   // 0: the reader may fill them, 1: the game may take them
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
static _Atomic int player_at[3];
static void save_shot(void) {
    static uint32_t line[4 + 960];
    SceDisplayFrameBuf shown = {.size = sizeof(shown)};
    if (sceDisplayGetFrameBuf(&shown, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0 || !shown.base) return;
    const SceUID out = sceIoOpen("ux0:data/gangstarrio/shot.raw", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (out < 0) return;
    // Copied first: the game draws into this buffer again two frames later.
    uint32_t *copy = malloc(shown.pitch * shown.height * 4u);
    if (copy) {
        memcpy(copy, shown.base, shown.pitch * shown.height * 4u);
        line[0] = shown.pitch; line[1] = (uint32_t)player_at[0]; line[2] = (uint32_t)player_at[1]; line[3] = (uint32_t)gangstar_test_switch;
        sceIoWrite(out, line, 16); sceIoWrite(out, copy, shown.pitch * shown.height * 4u); free(copy);
    }
    sceIoClose(out);
    sceIoRemove("ux0:data/gangstarrio/shot.req");
}
static void *reader(void *unused) {
    (void)unused;
    sceKernelChangeThreadPriority(0, 191);
    memcpy(read_values, cfg, sizeof(read_values));
    for (;; sceKernelDelayThread(500000)) {
        const SceUID wanted = sceIoOpen("ux0:data/gangstarrio/shot.req", SCE_O_RDONLY, 0);
        if (wanted >= 0) { sceIoClose(wanted); save_shot(); }
        if (atomic_load(&have_values)) continue;
        FILE *f = fopen(SPOT_FILE, "r");
        if (!f) continue;
        float *v = read_values;
        const int n = fscanf(f, "%f %f %f %f %f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7, v + 8, v + 9);
        fclose(f);
        if (n > 0) atomic_store(&have_values, 1);
    }
    return NULL;
}
static void read_cfg(void) {
    static int started;
    if (!started) { pthread_t thread; started = 1; if (!pthread_create(&thread, NULL, reader, NULL)) pthread_detach(thread); }
    if (!atomic_load(&have_values)) return;
    if (memcmp(read_values, cfg, sizeof(cfg))) { memcpy(cfg, read_values, sizeof(cfg)); hold = 300; gangstar_test_switch = cfg[9] == 1;
#ifdef GANGSTAR_GL_QUEUE
        extern int gangstar_glq_objects_off; gangstar_glq_objects_off = cfg[9] == 7;   // textures and buffers wait for the queue, as before
#endif

#ifdef GANGSTAR_TEXT_CACHE
        extern int gangstar_text_cache_off; gangstar_text_cache_off = cfg[9] == 4 ? 1 : cfg[9] == 5 ? 2 : cfg[9] == 6 ? 3 : 0;
#endif
    }
    if (cfg[9] == 3) lock_standoff();
    if (cfg[9] == 8) card_speed();
    if (cfg[9] == 10) gangstar_stdio_lock_test();
    if (cfg[9] == 9) *(volatile int *)16 = 1;   // to try the crash notes, and see what a crash looks like
    if (cfg[9] == 2) for (;;) sceKernelDelayThread(1000000);   // to try the freeze notes
    atomic_store(&have_values, 0);
}

/* The freeze of Dec 27, on purpose: another thread of the same priority waits on
 * this core with usleep(0) for something only this thread can give, while this
 * thread takes a short nap. How long until it gets its core back? */
static _Atomic int standoff_over, standoff_waiting;
static int standoff_waiter(SceSize size, void *argument) {
    (void)size; int (*nap)(useconds_t) = *(int (**)(useconds_t))argument;
    const uint64_t began = sceKernelGetProcessTimeWide();
    atomic_store(&standoff_waiting, 1);
    while (!atomic_load(&standoff_over) && sceKernelGetProcessTimeWide() - began < 3000000) nap(0);
    return 0;
}
// What one read of the game's archive costs, by size: places far apart, never read before.
static void card_speed(void) {
    static int done; if (done) return; done = 1;
    static const unsigned kib[] = {32, 64, 128, 256, 512, 1024};
    int fd = open("ux0:/data/gangstarrio/main.12030.com.gameloft.android.ANMP.GloftG4HM.obb", O_RDONLY); char *to = memalign(64, 1024 * 1024);
    unsigned us[7][12] = {{0}}; off_t at = 300 * 1024 * 1024;
    for (unsigned round = 0; fd >= 0 && to && round < 12; ++round) for (unsigned k = 0; k < 6; ++k) {
        uint64_t began = sceKernelGetProcessTimeWide();
        if (pread(fd, to, kib[k] * 1024, at) < 0) break;
        us[k][round] = (unsigned)(sceKernelGetProcessTimeWide() - began);
        if (!k) { began = sceKernelGetProcessTimeWide(); if (pread(fd, to, 32 * 1024, at + 32 * 1024) < 0) break; us[6][round] = (unsigned)(sceKernelGetProcessTimeWide() - began); }
        at += 7 * 1024 * 1024 + 32 * 1024;
    }
    for (unsigned k = 0; k < 7; ++k) {
        for (unsigned i = 1; i < 12; ++i) for (unsigned j = i; j && us[k][j] < us[k][j - 1]; --j) { unsigned v = us[k][j]; us[k][j] = us[k][j - 1]; us[k][j - 1] = v; }
        l_warn("RIO_CARD_SPEED kib=%u%s least_us=%u median_us=%u most_us=%u", k < 6 ? kib[k] : 32, k < 6 ? "" : " (the next one)", us[k][0], us[k][6], us[k][11]);
    }
    free(to); close(fd);
}
static void lock_standoff(void) {
    int gangstar_usleep(useconds_t);
    static int done; if (done) return; done = 1;
    int (*const naps[2])(useconds_t) = {usleep, gangstar_usleep};
    const int core = sceKernelGetThreadCpuAffinityMask(0);
    for (int i = 0; i < 6; ++i) {
        standoff_over = standoff_waiting = 0;
        const SceUID other = sceKernelCreateThread("standoff", standoff_waiter, sceKernelGetThreadCurrentPriority(), 0x4000, 0, core, NULL);
        sceKernelStartThread(other, sizeof(naps[i & 1]), &naps[i & 1]);
        const uint64_t began = sceKernelGetProcessTimeWide();
        while (!atomic_load(&standoff_waiting)) sceKernelDelayThread(20);
        sceKernelDelayThread(20);
        const uint64_t us = sceKernelGetProcessTimeWide() - began;
        standoff_over = 1;
        l_warn("RIO_STANDOFF sleep=%s core_mask=0x%x got_core_back_us=%u", i & 1 ? "new" : "old", core, (unsigned)us);
        sceKernelWaitThreadEnd(other, NULL, NULL); sceKernelDeleteThread(other);
    }
}
// Called once a frame, before the engine's step.
void gangstar_test_spot_frame(int gameplay) {
#ifdef GANGSTAR_TEXT_CACHE
    { void gangstar_text_cache_frame(void); gangstar_text_cache_frame(); }
#endif
    if (!gameplay || !have_saved) return;
    if (++playing == 60) hold = 300;   // long enough for the ground there to load
    if (playing > 60 && playing % 60 == 0) read_cfg();
    const uintptr_t player = *(uintptr_t *)(so_mod.text_base + PLAYER);
    if (!player) return;
    const uint64_t time = sceKernelGetProcessTimeWide();
    if (cfg[6] != 0 && playing > 60) { hold = hold ? hold : 1; if (time - before < 200000) turned += cfg[6] * (float)(time - before) * 1e-6f; if (turned > 360) turned -= 360; }
    else turned = 0;
    before = time;
    if (hold) {
        --hold;
        const float round = turned * 0.017453292f, wide = fabsf(cfg[7]);
        const V3 from = cfg[8] != 0 ? (V3){0, 0, 0} : saved;
        V3 at = {from.x + cfg[0] + sinf(round) * wide * 0.5f, from.y + cfg[1] + (1 - cosf(round)) * wide * 0.5f, from.z + cfg[2]};
        ((void (*)(uintptr_t, const V3 *))slot(player, 0x7c))(player, &at);   // Player::SetPosition
        const uintptr_t manager = ((uintptr_t (*)(void))(so_mod.text_base + CAMERA_INSTANCE))();
        const uintptr_t follow = manager ? *(uintptr_t *)(manager + 12) : 0;
        if (follow) {
            const float yaw = (cfg[3] + (cfg[7] < 0 ? 0 : turned)) * 0.017453292f;
            V3 *camera = (V3 *)(follow + 8);
            camera->x = at.x - cosf(yaw) * cfg[4]; camera->y = at.y - sinf(yaw) * cfg[4]; camera->z = at.z + cfg[5];
            // The game rebuilds the view every frame from a direction (from the point it looks at,
            // to the camera) and, while nobody turns it, from a height above that point.
            const float above = cfg[5] - LOOK_AT_HEIGHT, length = sqrtf(cfg[4] * cfg[4] + above * above);
            V3 *kept = (V3 *)(follow + 84);
            kept->x = -cosf(yaw) * cfg[4] / length; kept->y = -sinf(yaw) * cfg[4] / length; kept->z = above / length;
            **(float **)(so_mod.text_base + CAMERA_ABOVE) = above;
        }
    }
    { const V3 now_at = vector_from(player, 0x6c); player_at[0] = (int)now_at.x; player_at[1] = (int)now_at.y; }
    if (playing % 300 == 0) {
        const V3 at = vector_from(player, 0x6c);
        l_warn("RIO_TEST_SPOT player=%d,%d,%d yaw=%d hold=%u", (int)at.x, (int)at.y, (int)at.z, (int)cfg[3], hold);
    }
}

void gangstar_test_spot_install(void) {
    const uintptr_t address = so_mod.text_base + RESPAWN;
    uint32_t words[2], literals[2] = {0, 0}, code[6];
    memcpy(words, (void *)address, 8);
    const uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
    if (words[0] != 0xe92d47f0 || !rio_startup_trampoline(code, address, words, literals) ||
        target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) { l_warn("RIO_TEST_SPOT not installed"); return; }
    kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
    kuKernelFlushCaches((void *)target, sizeof(code));
    so_mod.patch_head = target + sizeof(code);
    respawn = (void *)target;
    hook_addr(address, (uintptr_t)on_respawn);
}
#endif
