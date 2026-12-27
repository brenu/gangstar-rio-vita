#include "gangstar_memory_relief.h"
#include "gangstar_glq.h"
#include "gangstar_lightmap_pool.h"
#include "gangstar_spill_pool.h"
#include "gangstar_jni_strings.h"
/* Gangstar Rio diagnostic loader, derived from the local Vita SO loader. */
#include "utils/init.h"
#include "utils/logger.h"
#include "utils/dialog.h"
#include "reimpl/controls.h"
#include "utils/glutil.h"

#include <falso_jni/FalsoJNI.h>
#include <so_util/so_util.h>
#include <psp2/kernel/processmgr.h>
#include <stdlib.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/power.h>
#include <vitaGL.h>
#include <psp2/io/stat.h>
#include <stdio.h>
#include <malloc.h>
#include "reimpl/io.h"
#include "gangstar_controls.h"
#include "gangstar_perf_policy.h"
#include "gangstar_archive_cache.h"
#include "gangstar_loose_index.h"
#include "gangstar_asset_perf.h"
#include "gangstar_wait_perf.h"
#include "gangstar_native_perf.h"
#include "gangstar_shader_warmup.h"
#include "gangstar_native_profile.h"
#include "gangstar_render_sample.h"
#include "gangstar_device_model.h"

// The Vita thread reproduces the Activity and GLSurfaceView lifecycle.
int _newlib_heap_size_user = 256 * 1024 * 1024;
const SceUInt32 sceUserMainThreadStackSize = 8 * 1024 * 1024;

so_module so_mod;
static jclass gangstar_game_class;
void gangstar_java_install(void);
void gangstar_save_startup(void);
void gangstar_java_poll(void);
void gangstar_capture(unsigned frame);
int gangstar_sync_selftest(void);
void gangstar_io_report(void);
void gangstar_native_startup_frame(void);
void gangstar_native_reuse_frame(unsigned);
void gangstar_native_reuse_report(void);
void gangstar_native_startup_report(unsigned frame);
void gangstar_native_phase_window_report(void);
void gangstar_heap_diag_report(unsigned frame);
void gangstar_audio_report(void);
void gangstar_audio_output_report(void);

#ifdef GANGSTAR_RELEASE_PERF_LOG
static volatile unsigned perf_pool_free[2];   // KiB
static void perf_note_pools(void *unused) {
    (void)unused;
    perf_pool_free[0] = (unsigned)(vglMemFree(VGL_MEM_VRAM) / 1024); perf_pool_free[1] = (unsigned)(vglMemFree(VGL_MEM_RAM) / 1024);
}
#ifndef GANGSTAR_GL_QUEUE
#define gangstar_glq_call(fn, argument) fn(argument)
#endif
#endif
static int gangstar_main(void) {
    soloader_init_all();
    gangstar_save_startup();
    gangstar_archive_init();
#ifdef GANGSTAR_LOOSE_PATH_INDEX
    // Not inside the log call: release builds drop l_info together with its arguments.
#ifdef GANGSTAR_SAVE_WRITER
    { void rio_save_writer_root(const char *); rio_save_writer_root(DATA_PATH "saves/"); }
    { void rio_save_prime(void); rio_save_prime(); }
#endif
    unsigned startup_absent=rio_loose_index_init(DATA_PATH);
    l_info("RIO_LOOSE_INDEX startup_absent=%u",startup_absent);
    (void)startup_absent;
    int overrides_error=0;
    unsigned overrides=rio_loose_index_init_overrides("../Documents/",&overrides_error);
    l_info("RIO_LOOSE_INDEX overrides_absent=%u opendir_errno=%d",overrides,overrides_error);
#endif
    if (gangstar_sync_selftest()) fatal_error("Vita synchronization self-test failed");
    gangstar_java_install();
    const char *archives[] = {
        DATA_PATH "main.12030.com.gameloft.android.ANMP.GloftG4HM.obb",
        DATA_PATH "patch.12136.com.gameloft.android.ANMP.GloftG4HM.obb"
    };
    const int64_t archive_sizes[] = {INT64_C(2119380688), INT64_C(3709754)};
    for (unsigned i = 0; i < 2; ++i) {
        SceIoStat native;
        stat64_bionic android;
        if (sceIoGetstat(archives[i], &native) < 0 || native.st_size != archive_sizes[i] ||
            stat_soloader(archives[i], &android) || android.st_size != archive_sizes[i])
            fatal_error("Gangstar: OBB size checkpoint failed: %s", archives[i]);
        FILE *f = fopen_soloader(archives[i], "rb");
        if (!f) fatal_error("Gangstar: cannot open staged OBB: %s", archives[i]);
        unsigned char header[16];
        size_t count = fread_soloader(header, 1, sizeof(header), f);
        fclose_soloader(f);
        if (count != sizeof(header)) fatal_error("Gangstar: cannot read OBB header: %s", archives[i]);
        l_success("Gangstar OBB verified: size=%lld at Android stat offset 48; header readable: %s",
            (long long)android.st_size, archives[i]);
    }

    jint (*on_load)(JavaVM *, void *) =
        (void *)so_symbol(&so_mod, "JNI_OnLoad");
    if (!on_load) {
        fatal_error("Gangstar diagnostic: libgl2jni.so has no JNI_OnLoad export");
        return 1;
    }

    l_info("Calling Gangstar JNI_OnLoad with the Vita Java bridge");
    jint version = on_load(&jvm, NULL);
    l_info("Gangstar JNI_OnLoad returned 0x%x", version);
    if (version < JNI_VERSION_1_2 || version > JNI_VERSION_1_6) {
        fatal_error("Gangstar diagnostic: unexpected JNI version 0x%x", version);
        return 1;
    }

    l_success("Gangstar native library loaded and JNI_OnLoad passed");
    // On Android, InAppBilling.init(Activity) also initializes the shared
    // AndroidOS VM/TLS bridge. The game later uses that bridge for platform
    // queries even without purchases. Initialize the platform layer directly.
    void (*platform_on_load)(JavaVM *) = (void *)so_symbol(&so_mod, "AndroidOS_JNIOnload");
    if (!platform_on_load) fatal_error("Gangstar: missing AndroidOS_JNIOnload");
    l_info("Initializing Gangstar AndroidOS VM/TLS bridge");
    platform_on_load(&jvm);
    l_success("Gangstar AndroidOS platform bridge initialized");

    jclass installer_class = (*jni).FindClass(
        &jni, "com/gameloft/android/ANMP/GloftG4HM/installer/GameInstaller");
    jclass game_class = (*jni).FindClass(
        &jni, "com/gameloft/android/ANMP/GloftG4HM/GL2JNILib");
    gangstar_game_class = game_class;
    if (!installer_class || !game_class) {
        fatal_error("Gangstar startup: could not create Java class handles");
        return 1;
    }

    l_info("Calling GameInstaller.initNative to reproduce Android startup ordering");
    void (*installer_init)(JNIEnv *, jclass) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_installer_GameInstaller_initNative");
    if (!installer_init) {
        fatal_error("Gangstar startup: missing GameInstaller.initNative export");
        return 1;
    }
    installer_init(&jni, installer_class);

    void (*installer_get_public_key)(JNIEnv *, jobject) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_installer_GameInstaller_getPublicKey");
    if (!installer_get_public_key) {
        fatal_error("Gangstar startup: missing GameInstaller.getPublicKey export");
        return 1;
    }
    l_info("Calling GameInstaller.getPublicKey to initialize the DRM key state");
    installer_get_public_key(&jni, installer_class);

    int **installer_latch = (int **)so_symbol(&so_mod, "lockPointer3");
    if (!installer_latch) {
        fatal_error("Gangstar startup: missing installer latch");
        return 1;
    }
    if (!*installer_latch) {
        *installer_latch = malloc(sizeof(**installer_latch));
        if (!*installer_latch) return 1;
        **installer_latch = 1;
    }
    l_warn("Vita startup");
    void (*installer_start)(JNIEnv *, jclass) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_installer_GameInstaller_nativeStart");
    if (!installer_start) return 1;
    l_info("Calling GameInstaller.nativeStart");
    installer_start(&jni, installer_class);
    void **lock_pointer4 = (void **)so_symbol(&so_mod, "lockPointer4");
    if (!lock_pointer4 || !*lock_pointer4) {
        fatal_error("Gangstar startup: nativeStart did not initialize lockPointer4");
        return 1;
    }
    l_success("Installer nativeStart initialized lockPointer4");

    void (*game_init)(JNIEnv *, jclass) =
        (void *)so_symbol(&so_mod,
            "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_init");
    if (!game_init) {
        fatal_error("Gangstar init: missing GL2JNILib.init export");
        return 1;
    }

    l_info("Calling GL2JNILib.init after installer startup");
    game_init(&jni, game_class);
    l_success("GL2JNILib.init returned");
    void (*set_paths)(JNIEnv *, jclass, jstring, jstring, jstring) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_setPaths");
    void (*init_gl)(JNIEnv *, jclass) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_initGL");
    void (*view_settings)(JNIEnv *, jclass) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_getViewSettings");
    void (*state_changed)(JNIEnv *, jclass, jboolean) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_stateChanged");
    void (*resize)(JNIEnv *, jclass, jint, jint) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_resize");
    void (*step)(JNIEnv *, jclass) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_step");
    if (!set_paths || !init_gl || !view_settings || !state_changed || !resize || !step)
        fatal_error("Gangstar: missing renderer JNI exports");
    gl_init();
    gangstar_install_new_relief();
    gangstar_shader_warmup();
    l_info("Calling Gangstar initGL and getViewSettings");
    init_gl(&jni, game_class);
    view_settings(&jni, game_class);
    // m.java reports how many shared EGL contexts actually got created.
    // vitaGL supplies one context, so request the engine's zero-extra fallback.
    void (*set_extra_contexts)(JNIEnv *, jclass, jint) = (void *)so_symbol(
        &so_mod, "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_setNumExtraContext");
    if (!set_extra_contexts) fatal_error("Gangstar: missing setNumExtraContext");
    set_extra_contexts(&jni, game_class, 0);
    l_info("Gangstar graphics: one Vita context, zero extra EGL contexts");
    l_info("Calling Gangstar stateChanged(true) and resize(960,544)");
    state_changed(&jni, game_class, JNI_TRUE);
    resize(&jni, game_class, 960, 544);
    l_info("Entering Gangstar frame loop");
#ifdef GANGSTAR_RELEASE_PERF_LOG
    void *(*perf_state_machine)(void) = (void *)so_symbol(&so_mod, "_ZN12StateMachine11getInstanceEv");
    int (*perf_is_gameplay)(void *) = (void *)so_symbol(&so_mod, "_ZN12StateMachine7isStateI9GS3DStuffEEbv");
    l_warn("RIO_PERF_CLOCK arm_mhz=%d bus_mhz=%d gpu_mhz=%d xbar_mhz=%d",
        scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
        scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
#endif
#ifndef GANGSTAR_RELEASE_BUILD
    GangstarPerfWindow performance = {0};
    struct { unsigned frame; uint64_t total, read, upload, cache, etc_free, etc_alloc, etc_swizzle, etc_setup; unsigned etc_calls, etc_reserved, etc_reused, etc_fallback, etc_migrated, etc_no_room, upload_width, upload_height;
        GangstarNativePerf native; GangstarWaitPerf waits; GangstarWaitEvent longest[3]; } hitches[64];
    unsigned hitch_count = 0, hitch_dropped = 0;
    unsigned slow_frames = 0, very_slow_frames = 0;
    uint64_t last_swap_end=0, outside_us=0, outside_worst=0, last_report_us=0;
    SceUID game_thread = sceKernelGetThreadId();
    uint64_t cpu_clock_before = 0;   // game-thread CPU time at the previous report
#endif
    for (unsigned frame = 0; ; ++frame) {
#ifndef GANGSTAR_RELEASE_BUILD
        uint64_t frame_begin = sceKernelGetProcessTimeWide();
        if (last_swap_end && frame_begin>=last_swap_end) {
            uint64_t gap=frame_begin-last_swap_end;
            outside_us+=gap; if (gap>outside_worst) outside_worst=gap;
        }
        SceKernelThreadInfo thread_before = {.size = sizeof(thread_before)};
        int thread_sample = frame < 32 ? sceKernelGetThreadInfo(game_thread, &thread_before) : -1;
        gangstar_io_frame_begin();
        gangstar_asset_frame();
#endif
        gangstar_wait_frame();
#ifdef GANGSTAR_REPEAT_CENSUS
        { void gangstar_repeat_census_frame(void); gangstar_repeat_census_frame(); }
#endif
#if !defined(GANGSTAR_RELEASE_BUILD) || (defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5)
        { void gangstar_script_trace_frame(unsigned); gangstar_script_trace_frame(frame); }
#endif
#ifdef GANGSTAR_SCRIPT_PACING
        { void gangstar_script_pace_frame(unsigned); gangstar_script_pace_frame(frame); }
#endif
#ifdef GANGSTAR_LOD_REPORT
        { void gangstar_lod_report(unsigned); gangstar_lod_report(frame); }
#endif
        gangstar_native_startup_frame();
        gangstar_native_reuse_frame(frame);
        gangstar_archive_frame(frame);
#ifdef GANGSTAR_ATLAS_STREAMING
        { void gangstar_atlas_stream_frame(void); gangstar_atlas_stream_frame(); }
#endif
        gangstar_hud_trace_poll();
        gangstar_java_poll();
        if (frame) controls_poll();
        gangstar_controls_poll();
        // q.java resets alpha as well as RGB before every native frame.
#ifdef GANGSTAR_GL_QUEUE
        gangstar_glq_clear(0.0f, 0.0f, 0.0f, 0.0f, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
#else
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
#endif
#ifndef GANGSTAR_RELEASE_BUILD
        uint64_t step_begin = sceKernelGetProcessTimeWide();
#endif
#ifdef GANGSTAR_RELEASE_PERF_LOG
        { void gangstar_freeze_note_frame(void); gangstar_freeze_note_frame(); }
#endif
#ifdef GANGSTAR_HEAP_CHECK
        { void gangstar_heap_check_frame(void); gangstar_heap_check_frame(); }
#endif
#ifdef GANGSTAR_TEST_SPOT
        { void gangstar_test_spot_frame(int);
          gangstar_test_spot_frame(perf_state_machine && perf_is_gameplay && perf_is_gameplay(perf_state_machine())); }
#endif
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
        { extern uint64_t rio_step_began; rio_step_began = sceKernelGetProcessTimeWide(); }
#endif
        step(&jni, game_class);
        gangstar_jni_strings_frame_end();

#ifndef GANGSTAR_RELEASE_BUILD
        uint64_t swap_begin = sceKernelGetProcessTimeWide();
#endif
#if defined(GANGSTAR_RELEASE_PERF_LOG)
        uint64_t perf_swap_begin = sceKernelGetProcessTimeWide();
#endif
        gl_swap();
#if defined(GANGSTAR_RELEASE_PERF_LOG)
        {   // Release FPS only: one line per 5 s, so release can be measured on its own.
            static uint64_t window_begin, last_end, worst, swap_total;
            static unsigned frames, over50, over100, gameplay_frames;
            uint64_t now = sceKernelGetProcessTimeWide();
            // Time blocked in vglSwapBuffers: waiting for the GPU to finish the
            // previous frame and for vblank. The rest of the frame is CPU work.
            swap_total += now - perf_swap_begin;
            if (last_end) {
                uint64_t d = now - last_end;
                if (d > worst) worst = d;
                over50 += d > 50000; over100 += d > 100000; ++frames;
#ifdef GANGSTAR_FUNC_TIMING
#if defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5
                { extern unsigned rio_frame_before, rio_frame_swap, rio_frame_after_report; extern uint64_t rio_step_began;
                  rio_frame_before = (unsigned)(rio_step_began - last_end); rio_frame_swap = (unsigned)(now - perf_swap_begin); rio_frame_after_report = frames == 1; }
#endif
                { void gangstar_func_timing_frame(unsigned); gangstar_func_timing_frame((unsigned)d); }
#endif
                if (perf_state_machine && perf_is_gameplay && perf_is_gameplay(perf_state_machine())) ++gameplay_frames;
#ifdef GANGSTAR_AB
                { void gangstar_ab_frame(int); gangstar_ab_frame(perf_state_machine && perf_is_gameplay && perf_is_gameplay(perf_state_machine())); }
#endif
            } else window_begin = now;
            last_end = now;
            if (now - window_begin >= 5000000 && frames) {
                uint64_t span = now - window_begin;
                unsigned fps10 = (unsigned)((uint64_t)frames * 10000000u / span);
                // Memory, for leak hunting: newlib heap (in use / free inside it), the kernel's
                // free user RAM, and vitaGL's free GPU (CDRAM) and RAM pools, in KiB.
                struct mallinfo heap = mallinfo();
                SceKernelFreeMemorySizeInfo kernel = {.size = sizeof(kernel)};
                sceKernelGetFreeMemorySize(&kernel);
                // vglMemFree walks vitaGL's pools: the GL worker looks, in its turn. Waiting for
                // it here made this report itself a 16 ms hitch. So the figures are one report old.
                gangstar_glq_call(perf_note_pools, NULL);
                {   // Where this was, so that a slow place found while playing can be measured again.
                    const uintptr_t player = perf_state_machine && perf_is_gameplay && perf_is_gameplay(perf_state_machine()) ? *(uintptr_t *)(so_mod.text_base + 0x101fb68u) : 0;   // Player::s_player
                    const uintptr_t cameras = player ? ((uintptr_t (*)(void))(so_mod.text_base + 0x50153cu))() : 0;   // CameraManager::getInstance
                    const uintptr_t follow = cameras ? *(uintptr_t *)(cameras + 12) : 0;
                    if (follow) {
                        float at[3]; const float *camera = (const float *)(follow + 8);
                        ((void (*)(float *, uintptr_t))*(void **)(*(uintptr_t *)player + 0x6c))(at, player);   // Character::GetPosition
                        l_warn("RIO_PLACE player=%d,%d,%d camera=%d,%d,%d", (int)at[0], (int)at[1], (int)at[2], (int)camera[0], (int)camera[1], (int)camera[2]);
                    }
                }
                l_warn("RIO_PERF_RELEASE frames=%u fps=%u.%u frame_us=%u worst_us=%u over50ms=%u over100ms=%u "
                    "swap_us=%u heap_used_k=%u heap_free_k=%u user_free_k=%u vram_free_k=%u vglram_free_k=%u gameplay_frames=%u arm_mhz=%d",
                    frames, fps10 / 10, fps10 % 10, (unsigned)(span / frames), (unsigned)worst, over50, over100,
                    (unsigned)(swap_total / frames),
                    (unsigned)heap.uordblks / 1024, (unsigned)heap.fordblks / 1024, kernel.size_user / 1024,
                    (unsigned)perf_pool_free[0], (unsigned)perf_pool_free[1], gameplay_frames,
                    scePowerGetArmClockFrequency());
                { void gangstar_thread_census_report(unsigned); gangstar_thread_census_report(frames); }
#ifdef GANGSTAR_NAME_INDEX
                { void gangstar_name_index_report(void); gangstar_name_index_report(); }
                { void gangstar_stdio_lock_counts(unsigned *, unsigned *); unsigned files, at_once; gangstar_stdio_lock_counts(&files, &at_once);
                  l_warn("RIO_STDIO_LOCK opened=%u at_once=%u", files, at_once); }
#endif
#ifdef GANGSTAR_LOOSE_PATH_INDEX
                { RioLooseIndexStats loose = rio_loose_index_stats();
                  l_warn("RIO_LOOSE_INDEX absent=%u skipped=%u invalidations=%u", loose.absent, loose.hits, loose.invalidations); }
#endif
#ifdef GANGSTAR_GL_QUEUE
                gangstar_glq_report(frames);
#endif
#ifdef GANGSTAR_PHYSICS_WALK
                { void gangstar_physics_walk_report(unsigned); gangstar_physics_walk_report(frames); }
#endif
#ifdef GANGSTAR_OCCLUSION
                { void gangstar_occlusion_report(unsigned); gangstar_occlusion_report(frames); }
#endif
#ifdef GANGSTAR_ANIM_WALK
                { void gangstar_anim_walk_report(unsigned); gangstar_anim_walk_report(frames); }
#endif
#ifdef GANGSTAR_KEPT_LISTS
                { void gangstar_kept_lists_report(unsigned); gangstar_kept_lists_report(frames); }
#endif
#ifdef GANGSTAR_MATERIAL_COPY
                { void gangstar_material_copy_report(unsigned); gangstar_material_copy_report(frames); }
#endif
#ifdef GANGSTAR_TEXT_CACHE
                { void gangstar_text_cache_report(unsigned); gangstar_text_cache_report(frames); }
#endif
#ifdef GANGSTAR_SKY_VIEW
                { void gangstar_sky_view_report(unsigned); gangstar_sky_view_report(frames); }
#endif
#ifdef GANGSTAR_HIDDEN_CHECK
                { void gangstar_hidden_check_report(unsigned); gangstar_hidden_check_report(frames); }
#endif
#ifdef GANGSTAR_STATIC_BUFFERS
                { void gangstar_static_buffers_report(unsigned); gangstar_static_buffers_report(frames); }
#endif
#ifdef GANGSTAR_OBJECT_COLLECT
                { void gangstar_object_collect_report(unsigned); gangstar_object_collect_report(frames); }
#endif
#ifdef GANGSTAR_POSE_SPLIT
                { void gangstar_pose_split_report(unsigned); gangstar_pose_split_report(frames); }
#endif
#ifdef GANGSTAR_NEON_SKIN
                { void gangstar_skin_neon_report(unsigned); gangstar_skin_neon_report(frames); }
#endif
#ifdef GANGSTAR_FUNC_TIMING
                { void gangstar_func_timing_report(unsigned); gangstar_func_timing_report(frames); }
#endif
#ifdef GANGSTAR_SKY_TIMING
                { void gangstar_sky_timing_report(unsigned); gangstar_sky_timing_report(frames); }
#endif
#ifdef GANGSTAR_DETAILED_RENDER_PROFILE
                gangstar_render_report();
#endif
#ifdef GANGSTAR_PEDESTRIAN_NEAR_MIPS
                { void gangstar_pedestrian_mips_report(void); gangstar_pedestrian_mips_report(); }
#endif
                {   // The game thread itself.
                    static uint64_t main_clocks; static uint32_t main_preempts; static SceUID main_id;
                    if (!main_id) main_id = sceKernelGetThreadId();
                    SceKernelThreadInfo info = {.size = sizeof(info)};
                    if (sceKernelGetThreadInfo(main_id, &info) >= 0) {
                        uint32_t p = info.threadPreemptCount + info.intrPreemptCount;
                        if (main_clocks)
                            l_warn("RIO_THREAD_CPU name=game prio=%d mask=0x%x cpu=%d run_us_per_frame=%u preempts=%u",
                                info.currentPriority, info.currentCpuAffinityMask, info.lastExecutedCpuId,
                                (unsigned)((info.runClocks - main_clocks) / frames), p - main_preempts);
                        main_clocks = info.runClocks; main_preempts = p;
                    }
#ifdef GANGSTAR_GL_QUEUE
                    static uint64_t worker_clocks; SceKernelThreadInfo worker = {.size = sizeof(worker)};
                    int gangstar_glq_thread(void); const int worker_id = gangstar_glq_thread();
                    if (worker_id > 0 && sceKernelGetThreadInfo(worker_id, &worker) >= 0) {
                        if (worker_clocks) l_warn("RIO_THREAD_CPU name=graphics run_us_per_frame=%u", (unsigned)((worker.runClocks - worker_clocks) / frames));
                        worker_clocks = worker.runClocks;
                    }
#endif
                }
                window_begin = now; frames = over50 = over100 = gameplay_frames = 0; worst = 0; swap_total = 0;
            }
        }
#endif
#ifndef GANGSTAR_RELEASE_BUILD
        uint64_t swap_end = sceKernelGetProcessTimeWide();
        last_swap_end=swap_end;
        gangstar_native_profile_frame(frame, swap_end - frame_begin);
        GangstarFrameIo frame_io = gangstar_io_frame_end();
        if (swap_end - frame_begin >= 50000) {
            if (hitch_count < 64) {
                GangstarAssetPerf timing = gangstar_asset_stats();
                GangstarArchiveFrame io_timing = gangstar_archive_frame_stats();
                unsigned i = hitch_count++;
                hitches[i].frame = frame; hitches[i].total = swap_end - frame_begin;
                hitches[i].read = frame_io.read_us; hitches[i].upload = timing.us[RIO_ASSET_TEXTURE];
                hitches[i].cache = io_timing.elapsed_us;
                hitches[i].etc_free=timing.us[RIO_ASSET_ETC_FREE]; hitches[i].etc_alloc=timing.us[RIO_ASSET_ETC_ALLOC];
                hitches[i].etc_swizzle=timing.us[RIO_ASSET_ETC_SWIZZLE]; hitches[i].etc_setup=timing.us[RIO_ASSET_ETC_SETUP];
                hitches[i].etc_calls=timing.calls[RIO_ASSET_ETC_SWIZZLE];
                hitches[i].etc_reserved=timing.calls[RIO_ASSET_ETC_RESERVE];
                hitches[i].etc_reused=timing.calls[RIO_ASSET_ETC_REUSE];
                hitches[i].etc_fallback=timing.calls[RIO_ASSET_ETC_FALLBACK];
                hitches[i].etc_migrated=timing.calls[RIO_ASSET_ETC_MIGRATED];
                hitches[i].etc_no_room=timing.calls[RIO_ASSET_ETC_NO_ROOM];
                hitches[i].upload_width=timing.max_width; hitches[i].upload_height=timing.max_height;
                hitches[i].native = (GangstarNativePerf){0}; hitches[i].waits = (GangstarWaitPerf){0};
                if (hitches[i].total>=100000) {
                    hitches[i].native=gangstar_native_stats(); hitches[i].waits=gangstar_wait_stats();
                    hitches[i].longest[0]=gangstar_wait_longest(RIO_WAIT_MUTEX);
                    hitches[i].longest[1]=gangstar_wait_longest(RIO_WAIT_COND);
                    hitches[i].longest[2]=gangstar_wait_longest(RIO_WAIT_FILE);
                }
            } else ++hitch_dropped;
        }
        // One completed frame, rather than one isolated read or a five-second
        // average. Log only severe stalls to avoid per-frame file traffic.
        if (swap_end - frame_begin >= 250000) {
            if (!thread_sample) {
                SceKernelThreadInfo after = {.size = sizeof(after)};
                if (!sceKernelGetThreadInfo(game_thread, &after))
                    l_info("RIO_THREAD_RUN frame=%u wall_us=%llu run_clocks=%llu releases=%u preemptions=%u",
                        frame, (unsigned long long)(swap_end - frame_begin),
                        (unsigned long long)(after.runClocks - thread_before.runClocks),
                        after.threadReleaseCount - thread_before.threadReleaseCount,
                        after.threadPreemptCount - thread_before.threadPreemptCount);
            }
            gangstar_wait_report(frame);
            gangstar_native_startup_report(frame);
            GangstarArchiveFrame archive_io = gangstar_archive_frame_stats();
            GangstarAssetPerf asset = gangstar_asset_stats();
            l_info("RIO_ASSET frame=%u texture_calls=%u texture_us=%llu compressed_bytes=%llu zlib_calls=%u zlib_us=%llu zlib_out=%llu shader_calls=%u shader_us=%llu",
                frame, asset.calls[RIO_ASSET_TEXTURE], (unsigned long long)asset.us[RIO_ASSET_TEXTURE],
                (unsigned long long)asset.bytes[RIO_ASSET_TEXTURE], asset.calls[RIO_ASSET_ZLIB],
                (unsigned long long)asset.us[RIO_ASSET_ZLIB], (unsigned long long)asset.bytes[RIO_ASSET_ZLIB],
                asset.calls[RIO_ASSET_SHADER], (unsigned long long)asset.us[RIO_ASSET_SHADER]);
            l_info("RIO_MIP frame=%u base_uploads=%u mip_uploads=%u generations=%u max_width=%u max_height=%u",
                frame, asset.base_uploads, asset.mip_uploads, asset.mip_generations, asset.max_width, asset.max_height);
            l_info("RIO_STALL frame=%u at_us=%llu total_us=%llu prep_us=%llu step_us=%llu swap_us=%llu main_read_us=%llu main_read_calls=%u main_read_bytes=%llu",
                frame, (unsigned long long)frame_begin,
                (unsigned long long)(swap_end - frame_begin),
                (unsigned long long)(step_begin - frame_begin),
                (unsigned long long)(swap_begin - step_begin),
                (unsigned long long)(swap_end - swap_begin),
                (unsigned long long)frame_io.read_us, frame_io.calls,
                (unsigned long long)frame_io.bytes);
            l_info("RIO_STALL_IO frame=%u calls=%u requested=%llu returned=%llu cache_path_us=%llu disk_calls=%u disk_bytes=%llu disk_us=%llu",
                frame, archive_io.calls, (unsigned long long)archive_io.requested,
                (unsigned long long)archive_io.returned,
                (unsigned long long)archive_io.elapsed_us, archive_io.disk_calls,
                (unsigned long long)archive_io.disk_bytes,
                (unsigned long long)archive_io.disk_us);
        }
        uint64_t previous_end = performance.last_end;
        if (previous_end && swap_end >= previous_end) {
            uint64_t duration = swap_end - previous_end;
            slow_frames += duration > 50000;
            very_slow_frames += duration > 100000;
        }
        GangstarPerfWindow sample;
        if (gangstar_perf_add(&performance, swap_begin, swap_end, &sample)) {
            uint64_t report_begin=sceKernelGetProcessTimeWide();
            unsigned fps = gangstar_perf_fps10(&sample);
            gangstar_native_phase_window_report();
#ifdef GANGSTAR_GL_CENSUS
            { void gangstar_gl_census_report(unsigned); gangstar_gl_census_report(sample.frames); }
#endif
#ifdef GANGSTAR_GL_QUEUE
            gangstar_glq_report(sample.frames);
#endif
#ifdef GANGSTAR_REPEAT_CENSUS
            { void gangstar_repeat_census_report(void); gangstar_repeat_census_report(); }
#endif
            { void gangstar_script_trace_report(unsigned); gangstar_script_trace_report(sample.frames); }
#if defined(GANGSTAR_STATIC_QUERY_MEMO) && !defined(GANGSTAR_REPEAT_CENSUS)
            { void gangstar_static_query_report(void); gangstar_static_query_report(); }
#endif
#ifdef GANGSTAR_FAST_SMALL_MEMCPY
            { void gangstar_memcpy_report(void); gangstar_memcpy_report(); }
#endif
#ifdef GANGSTAR_FIND_RANDOM_THROTTLE
            { void gangstar_find_random_report(void); gangstar_find_random_report(); }
#endif
            // CPU the game thread actually ran per frame. Near work_us means
            // CPU-bound; well below it means it waited (GPU, locks, I/O).
            SceKernelThreadInfo cpu_info = {.size = sizeof(cpu_info)};
            unsigned cpu_us = 0;
            if (!sceKernelGetThreadInfo(game_thread, &cpu_info)) {
                uint64_t clocks = cpu_info.runClocks;
                if (cpu_clock_before && clocks >= cpu_clock_before)
                    cpu_us = (unsigned)((clocks - cpu_clock_before) / sample.frames);
                cpu_clock_before = clocks;
            }
            l_info("RIO_PERF frames=%u fps=%u.%u work_us=%u swap_us=%u worst_us=%u over50ms=%u over100ms=%u outside_us=%llu outside_worst_us=%llu previous_report_us=%llu main_cpu_us=%u",
                (unsigned)sample.frames, fps/10, fps%10,
                (unsigned)(sample.work/sample.frames), (unsigned)(sample.swap/sample.frames),
                (unsigned)sample.worst, slow_frames, very_slow_frames,
                (unsigned long long)outside_us,(unsigned long long)outside_worst,(unsigned long long)last_report_us,
                cpu_us);
            outside_us=outside_worst=0;
            slow_frames = very_slow_frames = 0;
            for (unsigned i = 0; i < hitch_count; ++i)
                l_info("RIO_HITCH frame=%u total_us=%llu read_us=%llu texture_us=%llu cache_path_us=%llu",
                    hitches[i].frame, (unsigned long long)hitches[i].total, (unsigned long long)hitches[i].read,
                    (unsigned long long)hitches[i].upload, (unsigned long long)hitches[i].cache);
            for (unsigned i=0;i<hitch_count;++i) if (hitches[i].total>=100000) {
                GangstarNativePerf n=hitches[i].native; GangstarWaitPerf w=hitches[i].waits;
                l_info("RIO_HITCH_UPLOAD frame=%u texture_us=%llu etc_levels=%u retire_us=%llu allocation_us=%llu swizzle_us=%llu setup_us=%llu reserved=%u reused=%u fallback=%u migrated=%u no_room=%u max_width=%u max_height=%u",
                    hitches[i].frame,(unsigned long long)hitches[i].upload,hitches[i].etc_calls,
                    (unsigned long long)hitches[i].etc_free,(unsigned long long)hitches[i].etc_alloc,
                    (unsigned long long)hitches[i].etc_swizzle,(unsigned long long)hitches[i].etc_setup,
                    hitches[i].etc_reserved,hitches[i].etc_reused,hitches[i].etc_fallback,hitches[i].etc_migrated,
                    hitches[i].etc_no_room,hitches[i].upload_width,hitches[i].upload_height);
                l_info("RIO_HITCH_CPU frame=%u top=%s top_us=%llu calls=%u lookup_us=%llu dds_us=%llu animation_us=%llu resource_us=%llu world_us=%llu graphics_us=%llu stream_us=%llu file_load_us=%llu wait_file_us=%llu mutex_us=%llu cond_us=%llu sem_us=%llu sleep_us=%llu",
                    hitches[i].frame,n.top?n.top:"none",(unsigned long long)n.top_us,n.top_calls,
                    (unsigned long long)n.lookup,(unsigned long long)n.dds,(unsigned long long)n.animation,
                    (unsigned long long)n.resources,(unsigned long long)n.world,(unsigned long long)n.graphics,
                    (unsigned long long)n.streaming,(unsigned long long)n.file_load,
                    (unsigned long long)w.us[RIO_WAIT_FILE],(unsigned long long)w.us[RIO_WAIT_MUTEX],
                    (unsigned long long)w.us[RIO_WAIT_COND],(unsigned long long)w.us[RIO_WAIT_SEM],
                    (unsigned long long)w.us[RIO_WAIT_SLEEP]);
                for (unsigned j=0;j<3;++j) {
                    GangstarWaitEvent e=hitches[i].longest[j];
                    if (e.us>=5000) l_info("RIO_HITCH_WAIT frame=%u kind=%u op=%s elapsed_us=%llu caller=0x%x object=0x%x result=%d",
                        hitches[i].frame,e.kind,e.operation?e.operation:"unknown",(unsigned long long)e.us,
                        (unsigned)e.caller,(unsigned)e.object,e.result);
                    if(e.us>=5000 && e.kind==RIO_WAIT_COND)
                        l_info("RIO_HITCH_COND frame=%u setup_us=%llu before_signal_us=%llu resume_us=%llu cleanup_us=%llu relock_us=%llu signaled=%d signal_tid=%d",
                            hitches[i].frame,(unsigned long long)e.condition.setup_us,
                            (unsigned long long)e.condition.before_signal_us,(unsigned long long)e.condition.resume_us,
                            (unsigned long long)e.condition.cleanup_us,(unsigned long long)e.condition.relock_us,
                            e.condition.signaled,e.condition.signal_thread);
                    if(e.us>=5000 && e.path[0])
                        l_info("RIO_HITCH_PATH frame=%u op=%s elapsed_us=%llu result=%d errno=%d path=%s",
                            hitches[i].frame,e.operation,(unsigned long long)e.us,e.result,e.saved_errno,e.path);
                    if(e.us>=5000 && e.observed_owner>0) {
                        /* Snapshot was taken before acquisition, not a complete owner history.
                           Query only at report time, outside the measured game frame. */
                        SceKernelThreadInfo owner={0};owner.size=sizeof(owner);
                        int found=sceKernelGetThreadInfo(e.observed_owner,&owner);
                        l_info("RIO_HITCH_OWNER frame=%u observed_tid=%d info_result=%d name=%s priority=%d acquire_caller=0x%x",
                            hitches[i].frame,e.observed_owner,found,found<0?"unavailable":owner.name,
                            found<0?-1:owner.currentPriority,(unsigned)e.owner_acquire_site);
                    }
                }
            }
            if (hitch_dropped) l_info("RIO_HITCH dropped=%u", hitch_dropped);
            hitch_count = hitch_dropped = 0;
            gangstar_io_report();
            // AndroidGetDeviceModel calls (one per draw plus 7 per frame), answered
            // natively by GANGSTAR_DIRECT_DEVICE_MODEL; 0 when that option is off.
            l_info("RIO_DEVICE_MODEL calls=%u frames=%u", gangstar_device_model_calls(), (unsigned)sample.frames);
#ifdef GANGSTAR_VITA_PERF_PROFILE
            { void gangstar_vita_profile_report(void); gangstar_vita_profile_report(); }
#endif
            gangstar_heap_diag_report(frame);
            RioJniStringStats strings=gangstar_jni_strings_stats();
            l_info("RIO_JNI_STRINGS live=%u bytes=%u created=%u destroyed=%u globals=%u pins=%u",
                (unsigned)strings.live,(unsigned)strings.bytes,(unsigned)strings.created,
                (unsigned)strings.destroyed,(unsigned)strings.globals,(unsigned)strings.pins);
            gangstar_archive_report();
            { void gangstar_close_report(void); gangstar_close_report(); }
            { void gangstar_open_path_report(void); gangstar_open_path_report(); }
#ifndef GANGSTAR_RELEASE_BUILD
            { void gangstar_script_census_report(void); gangstar_script_census_report(); }
            { void gangstar_material_census_report(void); gangstar_material_census_report(); }
#endif
#if defined(GANGSTAR_HEIGHT_MEMO) && !defined(GANGSTAR_REPEAT_CENSUS)
            { void gangstar_height_memo_report(void); gangstar_height_memo_report(); }
#endif
            { void vglRamShaderStats(unsigned *, unsigned *, unsigned *, unsigned *);
              unsigned hits, misses, entries, bytes; vglRamShaderStats(&hits, &misses, &entries, &bytes);
              l_info("RIO_SHADER_RAM hits=%u misses=%u entries=%u bytes=%u", hits, misses, entries, bytes); }
#ifdef GANGSTAR_ATLAS_STREAMING
            { void gangstar_atlas_stream_report(void); gangstar_atlas_stream_report(); }
#endif
            gangstar_native_reuse_report();
            gangstar_audio_report();
            gangstar_audio_output_report();
            gangstar_upload_report();
            gangstar_log_report();
            last_report_us=sceKernelGetProcessTimeWide()-report_begin;
        }
        if (frame == 0 || frame == 29 || frame == 299) {
#ifdef GANGSTAR_GL_QUEUE
            gangstar_glq_drain();
#endif
            GLenum error = glGetError();
            l_success("Gangstar rendered frame %u; GL error=0x%x", frame + 1, error);
            struct mallinfo memory = mallinfo();
            l_info("Gangstar heap at frame %u: used=%u free=%u arena=%u",
                frame + 1, (unsigned)memory.uordblks,
                (unsigned)memory.fordblks, (unsigned)memory.arena);
        }
#endif
        sceKernelPowerTick(0);
    }
    return 0;
}

int main(void) {
    gangstar_log_start();
    l_info("Gangstar Rio diagnostic starting; title ID G4HM00001");
    l_info("Gangstar VitaGL flags: %s", GANGSTAR_VITAGL_BUILD_FLAGS);
    gangstar_lightmap_pool_init();
    gangstar_spill_init();
    int result = gangstar_main();
#ifdef GANGSTAR_SAVE_WRITER
    { int rio_save_finish(unsigned); rio_save_finish(5000); }
#endif
    gangstar_log_finish();
    sceKernelExitProcess(result);
    return result;
}

void controls_handler_key(int32_t keycode, ControlsAction action) {
    if (gangstar_controls_filter_key(keycode,action)) return;
    static void (*event)(JNIEnv *, jclass, jint, jboolean);
    if (!event) event = (void *)so_symbol(&so_mod,
        "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_keyEvent");
    if (event) event(&jni, gangstar_game_class, keycode, action == CONTROLS_ACTION_DOWN);
}

void controls_handler_touch(int32_t id, float x, float y, ControlsAction action) {
    static int fingers[6] = {-1, -1, -1, -1, -1, -1};
    int slot = -1;
    for (int i = 0; i < 6; ++i) if (fingers[i] == id) slot = i;
    if (slot < 0 && action == CONTROLS_ACTION_DOWN) {
        for (int i = 0; i < 6; ++i) if (fingers[i] < 0) { slot = i; fingers[i] = id; break; }
    }
    if (slot < 0) return;
    static void (*event)(JNIEnv *, jclass, jint, jint, jint, jint);
    if (!event) event = (void *)so_symbol(&so_mod,
        "Java_com_gameloft_android_ANMP_GloftG4HM_GL2JNILib_touchEvent");
    // GloftG4HM.onTouchEvent passes (0=up/1=down/2=move, x, y, pointerID).
    if (event) event(&jni, gangstar_game_class, action, (int)x, (int)y, slot);
    if (action == CONTROLS_ACTION_UP) fingers[slot] = -1;
}

void controls_handler_analog(ControlsStickId which, float x, float y, ControlsAction action) {
    (void)action;
    gangstar_controls_stick(which, x, y);
}
