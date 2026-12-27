/*
 * Copyright (C) 2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

/**
 * @file  patch.c
 * @brief Patching some of the .so internal functions or bridging them to native
 *        for better compatibility.
 */

#include <kubridge.h>
#include <so_util/so_util.h>
#include <stdio.h>
#include <string.h>
#include <vitasdk.h>

#ifdef __cplusplus
extern "C"
{
#endif
	extern so_module so_mod;
#ifdef __cplusplus
};
#endif

#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RX (0x0C20D050)

#include "utils/logger.h"
#include "utils/dialog.h"
#include "reimpl/sys.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include "gangstar_controls.h"
#include "gangstar_iap_offline.h"
#include "gangstar_device_model.h"
#include "gangstar_spawn_gc.h"
#include "gangstar_matrix.h"
void gangstar_vertex_xform_install(void);
void gangstar_atomics_install(void);
#ifdef GANGSTAR_VITA_PERF_PROFILE
void gangstar_vita_profile_apply(unsigned char *profile);
#endif

void __kuser_memory_barrier(void) {
	__sync_synchronize();
}

static bool atomic_block_ready;

void kuser_patch(so_module *module) {
	if (!atomic_block_ready) {
	SceKernelAllocMemBlockKernelOpt opt;
	memset(&opt, 0, sizeof(SceKernelAllocMemBlockKernelOpt));
	opt.size = sizeof(SceKernelAllocMemBlockKernelOpt);
	opt.attr = 0x1;
	opt.field_C = (SceUInt32)0x9A000000;
	if (kuKernelAllocMemBlock("atomic", SCE_KERNEL_MEMBLOCK_TYPE_USER_RX, 0x1000, &opt) < 0)
		fatal_error("Error could not allocate atomic block.");
	if (kuKernelMemProtect((void *)0x9A000000, (SceSize)0x1000, KU_KERNEL_PROT_EXEC | KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE) < 0)
		fatal_error("Error: could not protect the atomic helper block.");

	hook_addr(0x9A000FA0, (uintptr_t)__kuser_memory_barrier);
	hook_addr(0x9A000FC0, (uintptr_t)__atomic_cmpxchg);
	atomic_block_ready = true;
	}

	uint32_t patched_addr;
	for (uint32_t addr = module->text_base; addr + 4 <= module->text_base + module->text_size; addr += 4) {
		uint32_t *a = (uint32_t *)addr;
		if (*a == 0xFFFF0FC0) {
			l_debug("Patching 0x%x -> __kuser_cmpxchg", a);
			patched_addr = 0x9A000FC0;
			kuKernelCpuUnrestrictedMemcpy((void *)(addr), &patched_addr, sizeof(uint32_t));
		}
		else if (*a == 0xFFFF0FA0) {
			l_debug("Patching 0x%x -> __kuser_memory_barrier", a);
			patched_addr = 0x9A000FA0;
			kuKernelCpuUnrestrictedMemcpy((void *)(addr), &patched_addr, sizeof(uint32_t));
		}
	}
}

void so_patch_module(so_module *module) {
	kuser_patch(module);
}

static void gangstar_console_raw(const char *text) {
    if (text && *text) l_info("[Gangstar] %s", text);
}

static so_hook gangstar_profile_hook;
static unsigned char **gangstar_phone_profile;
static int (*gangstar_viewport_width)(void);
static int (*gangstar_viewport_height)(void);

static void gangstar_customize_profile(void) {
    // Preserve Android's special-device adjustments before adding the Vita.
    // This is the same restore/call/reapply convention as SO_CONTINUE, with
    // a void return type. Profile selection runs on the initialization thread.
    so_hook *hook = &gangstar_profile_hook;
    sceClibMemcpy((void *)hook->addr, hook->orig_instr, sizeof(hook->orig_instr));
    kuKernelFlushCaches((void *)hook->addr, sizeof(hook->orig_instr));
    ((void (*)(void))hook->addr)();
    sceClibMemcpy((void *)hook->addr, hook->patch_instr, sizeof(hook->patch_instr));
    kuKernelFlushCaches((void *)hook->addr, sizeof(hook->patch_instr));

    unsigned char *profile = *gangstar_phone_profile;
    if (!profile) fatal_error("Gangstar: missing selected phone profile");
    // Verified PerfProfile::Read layout in the supplied 1.2.1g library.
    const char *name;
    float ratio;
    memcpy(&name, profile + 0x30, sizeof(name));
    memcpy(&ratio, profile + 0x70, sizeof(ratio));
    int width = gangstar_viewport_width(), height = gangstar_viewport_height();
    float previous = ratio;
    if (width == 960 && height == 544 && name &&
        !strcmp(name, "DefaultProfile") && ratio == 1.0f) {
        // The resource selector accepts 544 as androidWVGA540, but the phone
        // profiles require an exact 540-pixel short edge. The unmatched
        // DefaultProfile then overrides hudImageRatio to 1 for wide screens.
        // Its atlas is still the 0.8-scale WVGA540 pair. Restore that atlas's
        // ratio before ASprite construction and gameswf texture queries.
        ratio = 0.8f;
        memcpy(profile + 0x70, &ratio, sizeof(ratio));
    }
    l_info("Gangstar Vita HUD profile: %s viewport=%dx%d hudImageRatio=%g -> %g",
        name ? name : "(null)", width, height, previous, ratio);
#ifdef GANGSTAR_VITA_PERF_PROFILE
    gangstar_vita_profile_apply(profile);
#endif
}

#ifdef GANGSTAR_DIRECT_DEVICE_MODEL
// Glitch's drawPrimitives<CProgrammableGLDriver> runs
//     if (strstr(AndroidGetDeviceModel(), "shield")) glFlush();
// after every glDrawElements/glDrawArrays (an NVIDIA Shield workaround), and
// Application::_Update/UpdateAfterMovie call it 7 more times per frame. Each
// call is a full JNI round trip: GetEnv, FindClass, GetStaticMethodID (linear
// strcmp over the method cache), CallStaticObjectMethod, GetStringUTFChars,
// four bridge mutexes, plus a local reference that forces the 8192-slot JNI
// string sweep at every frame end. The answer never changes, so give it
// directly. The original returns the same pointer for every call and nothing
// releases it, so a static writable buffer keeps the exact semantics.
static char gangstar_device_model_name[] = RIO_PHONE_MODEL;
#ifndef GANGSTAR_RELEASE_BUILD
static atomic_uint gangstar_device_model_count;
unsigned gangstar_device_model_calls(void) { return atomic_exchange(&gangstar_device_model_count, 0); }
#else
unsigned gangstar_device_model_calls(void) { return 0; }
#endif
static const char *gangstar_device_model(void) {
#ifndef GANGSTAR_RELEASE_BUILD
    atomic_fetch_add_explicit(&gangstar_device_model_count, 1, memory_order_relaxed);
#endif
    return gangstar_device_model_name;
}
static void gangstar_device_model_install(void) {
    uintptr_t address = so_symbol(&so_mod, "_Z21AndroidGetDeviceModelv");
    static const uint32_t expected[] = {0xe59f30ac, 0xe3a02000};
    if (!address || memcmp((void *)address, expected, sizeof(expected))) {
        l_warn("Gangstar: AndroidGetDeviceModel layout not recognised; JNI path kept");
        return;
    }
    hook_addr(address, (uintptr_t)gangstar_device_model);
    l_info("Gangstar: AndroidGetDeviceModel answered natively (%s)", RIO_PHONE_MODEL);
}
#else
unsigned gangstar_device_model_calls(void) { return 0; }
#endif

static void gangstar_patch_hud_profile(void) {
    uintptr_t customize = so_symbol(&so_mod, "_Z30customProfileForSpecialDevicesv");
    gangstar_phone_profile = (void *)so_symbol(&so_mod, "gPhonePerf");
    gangstar_viewport_width = (void *)so_symbol(&so_mod, "_ZN11Application16GetViewportWidthEv");
    gangstar_viewport_height = (void *)so_symbol(&so_mod, "_ZN11Application17GetViewportHeightEv");
    static const uint32_t expected[] = {0xe59f3030, 0xe79f3003};
    if (!customize || !gangstar_phone_profile || !gangstar_viewport_width ||
        !gangstar_viewport_height || memcmp((void *)customize, expected, sizeof(expected)))
        fatal_error("Gangstar: unsupported HUD profile customization layout");
    gangstar_profile_hook = hook_addr(customize, (uintptr_t)gangstar_customize_profile);
}

static so_hook gangstar_audio_hook;
static void (*gangstar_vox_lock)(void *), (*gangstar_vox_unlock)(void *);
static void (*gangstar_vox_fill)(void *);
static atomic_uint audio_callbacks, audio_nonzero, audio_peak, audio_worst_us;
static atomic_uint audio_entered, audio_locked, audio_filled;

static void gangstar_audio_callback(const void *queue, void *driver) {
    (void)queue;
    if (!driver) return;
#ifdef GANGSTAR_RELEASE_BUILD
    gangstar_vox_lock((unsigned char *)driver + 4);
    gangstar_vox_fill(driver);
    gangstar_vox_unlock((unsigned char *)driver + 4);
    return;
#else
    atomic_fetch_add_explicit(&audio_entered, 1, memory_order_relaxed);
    uint64_t started = sceKernelGetProcessTimeWide();
    // Exact native CallbackOSL sequence: lock driver mutex, refill, unlock.
    // Inspect the mixed PCM under that same lock; never log from this thread.
    gangstar_vox_lock((unsigned char *)driver + 4);
    atomic_fetch_add_explicit(&audio_locked, 1, memory_order_relaxed);
    gangstar_vox_fill(driver);
    atomic_fetch_add_explicit(&audio_filled, 1, memory_order_relaxed);
    const int16_t *pcm;
    uint32_t bytes;
    memcpy(&pcm, (unsigned char *)driver + 0xe4, sizeof(pcm));
    memcpy(&bytes, (unsigned char *)driver + 0xe8, sizeof(bytes));
    unsigned peak = 0;
    if (pcm && bytes <= 64 * 1024) {
        for (unsigned i = 0; i < bytes / sizeof(*pcm); ++i) {
            int value = pcm[i];
            unsigned magnitude = value < 0 ? (unsigned)-value : (unsigned)value;
            if (magnitude > peak) peak = magnitude;
        }
    }
    gangstar_vox_unlock((unsigned char *)driver + 4);
    atomic_fetch_add(&audio_callbacks, 1);
    if (peak) atomic_fetch_add(&audio_nonzero, 1);
    unsigned old = atomic_load(&audio_peak);
    while (peak > old && !atomic_compare_exchange_weak(&audio_peak, &old, peak)) {}
    unsigned elapsed = (unsigned)(sceKernelGetProcessTimeWide() - started);
    old = atomic_load(&audio_worst_us);
    while (elapsed > old && !atomic_compare_exchange_weak(&audio_worst_us, &old, elapsed)) {}
#endif
}

void gangstar_audio_report(void) {
    l_info("RIO_AUDIO_STAGES entered=%u locked=%u filled=%u",
        atomic_exchange(&audio_entered, 0), atomic_exchange(&audio_locked, 0),
        atomic_exchange(&audio_filled, 0));
    l_info("RIO_AUDIO_PCM callbacks=%u nonzero=%u peak=%u worst_callback_us=%u",
        atomic_exchange(&audio_callbacks, 0), atomic_exchange(&audio_nonzero, 0),
        atomic_exchange(&audio_peak, 0), atomic_exchange(&audio_worst_us, 0));
}
static void gangstar_audio_initialize(void *driver, void *settings) {
    so_hook *hook = &gangstar_audio_hook;
    sceClibMemcpy((void *)hook->addr, hook->orig_instr, sizeof(hook->orig_instr));
    kuKernelFlushCaches((void *)hook->addr, sizeof(hook->orig_instr));
    ((void (*)(void *, void *))hook->addr)(driver, settings);
    sceClibMemcpy((void *)hook->addr, hook->patch_instr, sizeof(hook->patch_instr));
    kuKernelFlushCaches((void *)hook->addr, sizeof(hook->patch_instr));
    // Read-only checkpoint: 0=uninitialized, 1=AudioTrack, 2=OpenSL.
    unsigned char *state = driver;
    uint32_t mode, engine, player, queue, pcm, bytes;
    memcpy(&mode, state + 0xa0, 4);
    memcpy(&engine, state + 0xcc, 4); memcpy(&player, state + 0xd8, 4);
    memcpy(&queue, state + 0xe0, 4); memcpy(&pcm, state + 0xe4, 4);
    memcpy(&bytes, state + 0xe8, 4);
    l_info("RIO_AUDIO driver=%p mode=%u engine=0x%x player=0x%x queue=0x%x pcm=0x%x bytes=%u",
        driver, mode, engine, player, queue, pcm, bytes);
}

static void gangstar_trace_audio_init(void) {
    uintptr_t init = so_symbol(&so_mod, "_ZN3vox13DriverAndroid4InitEPv");
    static const uint32_t expected[] = {0xe92d4070, 0xe2805004};
    if (!init || memcmp((void *)init, expected, sizeof(expected)))
        fatal_error("Gangstar: unsupported Vox audio initialization layout");
    gangstar_audio_hook = hook_addr(init, (uintptr_t)gangstar_audio_initialize);
    uintptr_t callback = so_symbol(&so_mod, "_ZN3vox13DriverAndroid11CallbackOSLEPKPK17SLBufferQueueItf_Pv");
    gangstar_vox_lock = (void *)so_symbol(&so_mod, "_ZN3vox5Mutex4LockEv");
    gangstar_vox_unlock = (void *)so_symbol(&so_mod, "_ZN3vox5Mutex6UnlockEv");
    gangstar_vox_fill = (void *)so_symbol(&so_mod, "_ZN3vox13DriverAndroid13DoCallbackOSLEv");
    static const uint32_t callback_expected[] = {0xe92d4070, 0xe2514000};
    if (!callback || !gangstar_vox_lock || !gangstar_vox_unlock || !gangstar_vox_fill ||
        memcmp((void *)callback, callback_expected, sizeof(callback_expected)))
        fatal_error("Gangstar: unsupported Vox audio callback layout");
    hook_addr(callback, (uintptr_t)gangstar_audio_callback);
}

#ifdef GANGSTAR_HIDE_TOUCH_BUTTONS
static void gangstar_skip_touch_draw(const void *unused) { (void)unused; }
static void gangstar_hide_touch_buttons(void) {
    // Draw-only hooks. gangstar_controls_init separately filters mapped touch
    // regions. Never suppress CHudManager's update or draw pass.
    static const struct { const char *symbol; uint32_t expected[2]; } draws[] = {
        {"_ZNK11AnalogStick6draw2dEv", {0xe92d4070, 0xe5903024}},
        {"_ZNK11SwipeButton6draw2dEv", {0xe52de004, 0xe5903024}},
        {"_ZNK12SlideControl6draw2dEv", {0xe92d4070, 0xe5903024}},
        {"_ZNK12SprintButton6draw2dEv", {0xe92d40f0, 0xe5903024}},
        {"_ZNK12ToggleButton6draw2dEv", {0xe52de004, 0xe5902024}},
        {"_ZNK13VirtualButton6draw2dEv", {0xe92d4010, 0xe5903024}},
        {"_ZNK14AnimatedButton6draw2dEv", {0xe92d4030, 0xed2d8b02}},
        {"_ZNK5Wheel6draw2dEv", {0xe92d4ff0, 0xed2d8b04}},
        {"_ZN11CHudManager15drawNitroButtonEPKv", {0xe59f30ac, 0xe92d4070}},
        {"_ZN11CHudManager17drawGrenadeButtonEPKv", {0xe92d47f0, 0xed2d8b02}},
        {"_ZN11CHudManager24drawNitroIndicatorButtonEPKv", {0xe59f30ac, 0xe92d4070}}
    };
    for (unsigned i = 0; i < sizeof(draws) / sizeof(*draws); ++i) {
        uintptr_t address = so_symbol(&so_mod, draws[i].symbol);
        if (!address || memcmp((const void *)address, draws[i].expected, 8)) {
            l_warn("Touch draw hide skipped: %s signature mismatch", draws[i].symbol);
            continue;
        }
        hook_addr(address, (uintptr_t)gangstar_skip_touch_draw);
    }
    l_info("Gangstar touch-button drawing hidden; HUD state retained");
}
#endif

void gangstar_native_startup_install(void);
#include "gangstar_native_profile.h"
// Mission-intro callbacks may outlive the shared MenuMgr layout during a
// state transition. Never dispatch through a layout that has been released.
static void *(*mission_intro_menu)(void);
static unsigned char *mission_intro_active;
static void (*mission_intro_original[2])(void *,void *);
static unsigned mission_intro_missing[2];
static void *(*mission_intro_allocate)(unsigned,const char *,int,int);
static void (*mission_intro_construct)(void *),(*mission_intro_destroy)(void *);
static void *(*mission_intro_hud)(void);
static void (*mission_intro_hide)(void *),(*mission_intro_deactivate)(void *);
static int mission_intro_repairing;
static int mission_intro_is_top(void *state,void *machine) {
    if(!machine)return 0;
    uintptr_t *begin=(void *)((uintptr_t *)machine)[4];
    uintptr_t *end=(void *)((uintptr_t *)machine)[5];
    if(!begin || (uintptr_t)end<=(uintptr_t)begin ||
       (uintptr_t)end-(uintptr_t)begin>64*sizeof(uintptr_t))return 0;
    return end[-1]==(uintptr_t)state;
}
static int mission_intro_restore(void *menu,void *state,void *machine) {
    // C++ construction happens before the state handoff destroys old states.
    // Re-create a lost shared layout only for the live, topmost intro state.
    if(!menu || mission_intro_repairing || !mission_intro_is_top(state,machine))return 0;
    mission_intro_repairing=1;
    void *layout=mission_intro_allocate(12,"Vita mission intro",0,1);
    if(!layout){mission_intro_repairing=0;return 0;}
    mission_intro_construct(layout);
    uintptr_t existing=0;memcpy(&existing,(char *)menu+0x24,sizeof(existing));
    if(!mission_intro_is_top(state,machine) || existing) {
        mission_intro_destroy(layout);mission_intro_repairing=0;
        return existing && mission_intro_is_top(state,machine);
    }
    uintptr_t value=(uintptr_t)layout;memcpy((char *)menu+0x24,&value,sizeof(value));
    void *hud=mission_intro_hud();
    if(hud){mission_intro_hide(hud);mission_intro_deactivate(hud);}
    *mission_intro_active=1;
    mission_intro_repairing=0;
    l_info("RIO_MISSION_INTRO restored_layout state=%p layout=%p",state,layout);
    return 1;
}
static void mission_intro_dispatch(unsigned kind,void *state,void *machine) {
    void *menu=mission_intro_menu();uintptr_t layout=0;
    if(menu)memcpy(&layout,(char *)menu+0x24,sizeof(layout));
    if(!layout && !mission_intro_restore(menu,state,machine)) {
        if(mission_intro_missing[kind]++<4)
            l_warn("RIO_MISSION_INTRO missing_layout callback=%s active=%u state=%p machine=%p",
                kind?"draw2d":"update",(unsigned)*mission_intro_active,state,machine);
        return;
    }
    mission_intro_original[kind](state,machine);
}
static void mission_intro_update(void *state,void *machine) {mission_intro_dispatch(0,state,machine);}
static void mission_intro_draw2d(void *state,void *machine) {mission_intro_dispatch(1,state,machine);}
static void gangstar_mission_intro_guard(void) {
    uintptr_t table=so_symbol(&so_mod,"_ZTV14GSMissionIntro");
    uintptr_t update=so_symbol(&so_mod,"_ZN14GSMissionIntro6updateEP12StateMachine");
    uintptr_t draw=so_symbol(&so_mod,"_ZN14GSMissionIntro6draw2dEPK12StateMachine");
    mission_intro_menu=(void *)so_symbol(&so_mod,"_ZN7MenuMgr11getInstanceEv");
    mission_intro_active=(void *)so_symbol(&so_mod,"_ZN12StateMachine16s_isMissionIntroE");
    mission_intro_allocate=(void *)so_symbol(&so_mod,"_Z11CustomAllocjPKcii");
    mission_intro_construct=(void *)so_symbol(&so_mod,"_ZN18MissionIntroLayoutC1Ev");
    mission_intro_destroy=(void *)so_symbol(&so_mod,"_ZN18MissionIntroLayoutD0Ev");
    mission_intro_hud=(void *)so_symbol(&so_mod,"_ZN11CHudManager11getInstanceEv");
    mission_intro_hide=(void *)so_symbol(&so_mod,"_ZN11CHudManager4hideEv");
    mission_intro_deactivate=(void *)so_symbol(&so_mod,"_ZN11CHudManager16deactivateScreenEv");
    if(!table || !update || !draw || !mission_intro_menu || !mission_intro_active ||
       !mission_intro_allocate || !mission_intro_construct || !mission_intro_destroy ||
       !mission_intro_hud || !mission_intro_hide || !mission_intro_deactivate ||
       *(uint32_t *)(table+36)!=update || *(uint32_t *)(table+44)!=draw) {
        l_warn("Mission intro guard skipped: unsupported vtable layout");return;
    }
    mission_intro_original[0]=(void *)update;mission_intro_original[1]=(void *)draw;
    uint32_t replacement=(uintptr_t)mission_intro_update;
    kuKernelCpuUnrestrictedMemcpy((void *)(table+36),&replacement,sizeof(replacement));
    replacement=(uintptr_t)mission_intro_draw2d;
    kuKernelCpuUnrestrictedMemcpy((void *)(table+44),&replacement,sizeof(replacement));
    kuKernelFlushCaches((void *)(table+36),12);
    l_info("Gangstar mission intro: missing-layout update/draw protection installed");
}

// FPS init already falls back to the target position when both model nodes
// are absent. Its enter/update paths omit that check. At these two verified
// calls the target position is the next vector on the native stack.
static float *(*fps_scene_position)(float *,const void *);
static unsigned fps_missing_node;
static float *fps_optional_position(float *out,const void *node) {
    if(node)return fps_scene_position(out,node);
    memcpy(out,out+3,3*sizeof(float));
    if(fps_missing_node++<8)
        l_warn("RIO_FPS_CAMERA missing_scene_node fallback=target_position count=%u",fps_missing_node);
    return out;
}
static void gangstar_fps_camera_guard(void) {
    uintptr_t enter=so_symbol(&so_mod,"_ZN9FPSCamera5enterEv");
    uintptr_t update=so_symbol(&so_mod,"_ZN9FPSCamera6updateEf");
    uintptr_t getter=so_symbol(&so_mod,"_ZNK6glitch5scene10ISceneNode19getAbsolutePositionEv");
    uintptr_t sites[2]={enter+0x60,update+0x11c};
    const uint32_t expected[2][2]={{0xe28d0068,0xeb064636},{0xe28d0070,0xeb064511}};
    uintptr_t veneer=(so_mod.patch_head+3)&~(uintptr_t)3;
    if(!enter || !update || !getter || veneer<so_mod.patch_base ||
       veneer>so_mod.patch_base+so_mod.patch_size ||
       8>so_mod.patch_base+so_mod.patch_size-veneer)return;
    uint32_t branches[2];
    for(unsigned i=0;i<2;++i) {
        if(memcmp((void *)(sites[i]-4),expected[i],sizeof(expected[i]))) {
            l_warn("FPS camera guard skipped: unsupported call site");return;
        }
        intptr_t delta=(intptr_t)veneer-(intptr_t)(sites[i]+8);
        if((delta&3) || delta< -33554432 || delta>33554428) {
            l_warn("FPS camera guard skipped: branch out of range");return;
        }
        branches[i]=0xeb000000u|((uint32_t)(delta/4)&0x00ffffffu);
    }
    fps_scene_position=(void *)getter;
    uint32_t code[2]={0xe51ff004,(uintptr_t)fps_optional_position};
    kuKernelCpuUnrestrictedMemcpy((void *)veneer,code,sizeof(code));
    kuKernelFlushCaches((void *)veneer,sizeof(code));so_mod.patch_head=veneer+sizeof(code);
    for(unsigned i=0;i<2;++i) {
        kuKernelCpuUnrestrictedMemcpy((void *)sites[i],&branches[i],sizeof(uint32_t));
        kuKernelFlushCaches((void *)sites[i],sizeof(uint32_t));
    }
    l_info("Gangstar FPS camera: optional scene-node position fallback installed");
}

// From the third launch, GS3DStuff::streamingUpdate opens the store review
// popup through MenuMgr's main menu layout, which is null during gameplay.
// This flag is its only gate, and nothing else reads it (ELF 3b7f7c).
static void gangstar_review_popup_guard(void) {
    unsigned char *enabled = (unsigned char *)so_symbol(&so_mod, "is_show_review");
    if (!enabled || *enabled != 1) {
        l_warn("Gangstar: review popup flag not recognised; left unchanged");return;
    }
    *enabled = 0;
    l_info("Gangstar: store review popup disabled");
}

#ifdef GANGSTAR_SKIP_TRACKING_SAVE
// glot::TrackingManager::updateSaveFile rewrites Gameloft's analytics queue
// file on the memory card (~100 ms on the frame thread, about once a minute).
// Nothing ever uploads it on Vita, and no caller uses a return value.
static void gangstar_skip_tracking_save(void *self) { (void)self; }
static void gangstar_tracking_save_guard(void) {
    uintptr_t save = so_symbol(&so_mod, "_ZN4glot15TrackingManager14updateSaveFileEv");
    static const uint32_t expected[] = {0xe92d4ff0, 0xe59f482c};
    if (save && !memcmp((void *)save, expected, sizeof(expected))) {
        hook_addr(save, (uintptr_t)gangstar_skip_tracking_save);
        l_info("Gangstar: analytics tracking-file writes disabled");
    } else l_warn("Gangstar: tracking save layout not recognised; left enabled");
}
#endif

// The Vita buttons reach the game as Android key events, which glf turns into
// keyboard events, and EventManager::updateEvents forwards every keyboard
// release to the developer DebugConsole. Its profiles hold raw object pointers
// and cheat keys: DP_Driving is toggled on with each vehicle control handler,
// can stay on after its vehicle is destroyed, and the next button release read
// through the freed vehicle (core dump 1795751956, ELF 5272d0). Android phones
// without a keyboard never sent these events during play.
static void gangstar_skip_debug_keys(void *console, const void *event) { (void)console; (void)event; }
static void gangstar_debug_console_guard(void) {
    uintptr_t keys = so_symbol(&so_mod, "_ZN12DebugConsole15onKeyboardEventERKN3glf13KeyboardEventE");
    static const uint32_t expected[] = {0xe92d41f0, 0xe1a05001, 0xe5911014};
    if (!keys || memcmp((void *)keys, expected, sizeof(expected))) {
        l_warn("Gangstar: debug console key handler not recognised; left enabled");
        return;
    }
    hook_addr(keys, (uintptr_t)gangstar_skip_debug_keys);
    l_info("Gangstar: debug console keys disabled");
}

#ifdef GANGSTAR_NEON_MATRIX
static void gangstar_matrix_guard(void) {
    uintptr_t mult34 = so_symbol(&so_mod, "_ZNK6glitch4core6detail12CMatrix4BaseIfE6mult34ERKS3_RS3_");
    static const uint32_t expected[] = {0xe92d4010, 0xe1a04002, 0xe5d02040, 0xe3520000};
    if (!mult34 || memcmp((void *)mult34, expected, sizeof(expected))) {
        l_warn("Gangstar: matrix mult34 layout not recognised; left scalar");
        return;
    }
#ifndef GANGSTAR_RELEASE_BUILD
    {
        // Per-call cost of the engine's version against ours, before hooking.
        typedef void *(*Mult34)(const void *, const void *, void *);
        static GangstarMatrix4 m[3];
        for (unsigned i = 0; i < 16; ++i) { m[0].m[i] = 0.25f * (float)i + 1.0f; m[1].m[i] = 1.5f - 0.125f * (float)i; }
        Mult34 engine = (Mult34)mult34;
        uint64_t began = sceKernelGetProcessTimeWide();
        for (unsigned i = 0; i < 100000; ++i) { engine(&m[0], &m[1], &m[2]); m[0].m[12] = m[2].m[13] * 0.5f; }
        uint64_t engine_us = sceKernelGetProcessTimeWide() - began;
        float engine_check = m[2].m[14];
        for (unsigned i = 0; i < 16; ++i) m[0].m[i] = 0.25f * (float)i + 1.0f;
        began = sceKernelGetProcessTimeWide();
        for (unsigned i = 0; i < 100000; ++i) { gangstar_matrix_mult34(&m[0], &m[1], &m[2]); m[0].m[12] = m[2].m[13] * 0.5f; }
        uint64_t neon_us = sceKernelGetProcessTimeWide() - began;
        l_info("RIO_MATRIX_BENCH calls=100000 engine_us=%llu neon_us=%llu engine_last=%f neon_last=%f",
            (unsigned long long)engine_us, (unsigned long long)neon_us, (double)engine_check, (double)m[2].m[14]);
    }
#endif
    hook_addr(mult34, (uintptr_t)gangstar_matrix_mult34);
    l_info("Gangstar: matrix mult34 vectorised");
}
#endif

static int gangstar_spawn_gc_vtable(const void *vtable) {
    uintptr_t address = (uintptr_t)vtable;
    if (address & 3) return 0;
    for (int i = 0; i < so_mod.n_data; ++i)
        if (address >= so_mod.data_base[i] && address - so_mod.data_base[i] < so_mod.data_size[i]) return 1;
    return 0;
}
static void gangstar_spawn_gc_update(void *manager, int elapsed) {
    (void)manager; (void)elapsed;
    gangstar_spawn_gc_collect(gangstar_spawn_gc_queue, gangstar_spawn_gc_vtable);
}
static void gangstar_spawn_gc_guard(void) {
    uintptr_t collect = so_symbol(&so_mod, "_ZN8SpawnMgr22UpdateGarbageCollectorEi");
    GangstarObjectVector *queue = (void *)so_symbol(&so_mod, "gToDelete");
    static const uint32_t expected[] = {0xe92d4070, 0xe59f404c, 0xe59f504c, 0xe08f4004};
    if (!collect || !queue || memcmp((void *)collect, expected, sizeof(expected))) {
        l_warn("Gangstar: spawn garbage collector layout not recognised; left unguarded");
        return;
    }
    gangstar_spawn_gc_queue = queue;
    hook_addr(collect, (uintptr_t)gangstar_spawn_gc_update);
    l_info("Gangstar: spawn garbage collector guarded");
}

// ScriptCommands::ActorWaitGetIn::update calls Script::findObject on its
// vehicle name every frame and then discards the result (r0 is overwritten on
// every path). For ordinary names that is a linear by-name scan of every object
// list and spawn zone, about 3 ms a frame while a mission waits for the player
// to get in. All findObject branches are getters, so the call is replaced by a nop.
static void gangstar_wait_get_in_guard(void) {
    uintptr_t update = so_symbol(&so_mod, "_ZN14ScriptCommands14ActorWaitGetIn6updateEi");
    uintptr_t find = so_symbol(&so_mod, "_ZNK6Script10findObjectERKSbIcSt11char_traitsIcE13GameAllocatorIcEE");
    static const uint32_t expected[] = {0xe92d41f0, 0xe5903004, 0xe1a04000, 0xe2801014,
                                        0xe1a00003, 0xe5935018, 0, 0xe5d43018};
    uint32_t want[8];
    memcpy(want, expected, sizeof(want));
    if (update && find) want[6] = 0xeb000000u | ((uint32_t)(((intptr_t)find - (intptr_t)(update + 24) - 8) / 4) & 0x00ffffffu);
    if (!update || !find || memcmp((void *)update, want, sizeof(want))) {
        l_warn("Gangstar: ActorWaitGetIn layout not recognised; left unchanged");
        return;
    }
    static const uint32_t nop = 0xe1a00000;
    kuKernelCpuUnrestrictedMemcpy((void *)(update + 24), &nop, sizeof(nop));
    kuKernelFlushCaches((void *)(update + 24), sizeof(nop));
    l_info("Gangstar: ActorWaitGetIn per-frame name lookup removed");
}

void so_patch(void) {
	so_patch_module(&so_mod);
	uintptr_t console = so_symbol(&so_mod, "_ZN3glf7Console8PrintRawEPKc");
	if (console) hook_addr(console, (uintptr_t)gangstar_console_raw);
	gangstar_patch_hud_profile();
#ifdef GANGSTAR_DIRECT_DEVICE_MODEL
	gangstar_device_model_install();
#endif
	gangstar_controls_init();
    gangstar_mission_intro_guard();
    gangstar_fps_camera_guard();
    gangstar_review_popup_guard();
    gangstar_spawn_gc_guard();
    gangstar_wait_get_in_guard();
#ifdef GANGSTAR_NAME_INDEX
    { void gangstar_name_index_install(void); gangstar_name_index_install(); }
#endif
#if defined(GANGSTAR_MODEL_PREREAD) || (defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5)
    { void gangstar_model_preread_install(void); gangstar_model_preread_install(); }
#endif
#ifdef GANGSTAR_RECLAIM_NO_WAIT
    { void gangstar_reclaim_install(void); gangstar_reclaim_install(); }
#endif
#ifdef GANGSTAR_FIND_RANDOM_THROTTLE
    { void gangstar_find_random_install(void); gangstar_find_random_install(); }
#endif
#if defined(GANGSTAR_FAST_SMALL_MEMCPY) && !defined(GANGSTAR_RELEASE_BUILD)
    { void gangstar_memcpy_bench(void); gangstar_memcpy_bench(); }
#endif
    gangstar_debug_console_guard();
#ifdef GANGSTAR_NEON_MATRIX
    gangstar_matrix_guard();
#endif
#ifdef GANGSTAR_SCENE_TRANSFORM
    { void gangstar_scene_transform_install(void); gangstar_scene_transform_install(); }
#endif
#ifdef GANGSTAR_NEON_VERTEX_XFORM
    gangstar_vertex_xform_install();
#endif
#ifdef GANGSTAR_NEON_MORPH
    { void gangstar_morph_neon_install(void); gangstar_morph_neon_install(); }
#endif
#ifdef GANGSTAR_DIRECT_ATOMICS
    gangstar_atomics_install();
#endif
#ifdef GANGSTAR_UDIV_VFP
    { void gangstar_udiv_vfp_install(void); gangstar_udiv_vfp_install(); }
#endif
#ifdef GANGSTAR_REPEAT_CENSUS
    { void gangstar_repeat_census_install(void); gangstar_repeat_census_install(); }
#endif
#if !defined(GANGSTAR_RELEASE_BUILD) || (defined(GANGSTAR_FUNC_TIMING_ZOOM) && GANGSTAR_FUNC_TIMING_ZOOM == 5)
    { void gangstar_script_trace_install(void); gangstar_script_trace_install(); }
#endif
#if defined(GANGSTAR_STATIC_QUERY_MEMO) && !defined(GANGSTAR_REPEAT_CENSUS)
    // The census wraps the same function.
    { void gangstar_static_query_install(void); gangstar_static_query_install(); }
#endif
#ifdef GANGSTAR_SCRIPT_PACING
    { void gangstar_script_pace_install(void); gangstar_script_pace_install(); }
#endif
#if defined(GANGSTAR_GPU_SKINNING) && !defined(GANGSTAR_REPEAT_CENSUS)
    // The census already wraps overrideVertexStreams and applies the same guard.
    { void gangstar_gpu_skin_batch_install(void); gangstar_gpu_skin_batch_install(); }
#endif
#if defined(GANGSTAR_HEIGHT_MEMO) && !defined(GANGSTAR_REPEAT_CENSUS)
    // The census wraps the same function; the memo is installed only without it.
    { void gangstar_height_memo_install(void); gangstar_height_memo_install(); }
#endif
#ifdef GANGSTAR_SKY_TIMING
    { void gangstar_sky_timing_install(void); gangstar_sky_timing_install(); }
#endif
#ifdef GANGSTAR_OCCLUSION
    { void gangstar_occlusion_install(void); gangstar_occlusion_install(); }
#endif
#ifdef GANGSTAR_ANIM_WALK
    { void gangstar_anim_walk_install(void); gangstar_anim_walk_install(); }
#endif
#ifdef GANGSTAR_MATERIAL_COPY
    { void gangstar_material_copy_install(void); gangstar_material_copy_install(); }
#endif
#ifdef GANGSTAR_KEPT_LISTS
    { void gangstar_kept_lists_install(void); gangstar_kept_lists_install(); }
#endif
#ifdef GANGSTAR_TEXT_CACHE
    { void gangstar_text_cache_install(void); gangstar_text_cache_install(); }
#endif
#ifdef GANGSTAR_GL_QUEUE
    { void gangstar_glq_patch(void); gangstar_glq_patch(); }
#endif
#ifdef GANGSTAR_SKY_VIEW
    { void gangstar_sky_view_install(void); gangstar_sky_view_install(); }
#endif
#ifdef GANGSTAR_HIDDEN_CHECK
    { void gangstar_hidden_check_install(void); gangstar_hidden_check_install(); }
#endif
#ifdef GANGSTAR_TEST_SPOT
    { void gangstar_test_spot_install(void); gangstar_test_spot_install(); }
#endif
#ifdef GANGSTAR_PHYSICS_WALK
    { void gangstar_physics_walk_install(void); gangstar_physics_walk_install(); }
#endif
#ifdef GANGSTAR_STATIC_BUFFERS
    { void gangstar_static_buffers_install(void); gangstar_static_buffers_install(); }
#endif
#ifdef GANGSTAR_OBJECT_COLLECT
    { void gangstar_object_collect_install(void); gangstar_object_collect_install(); }
#endif
#ifdef GANGSTAR_POSE_SPLIT
    { void gangstar_pose_split_install(void); gangstar_pose_split_install(); }
#endif
#ifdef GANGSTAR_NEON_SKIN
    { void gangstar_skin_neon_install(void); gangstar_skin_neon_install(); }
#endif
    gangstar_iap_offline_install();
#ifdef GANGSTAR_HIDE_TOUCH_BUTTONS
	gangstar_hide_touch_buttons();
#endif
	gangstar_trace_audio_init();
#ifdef GANGSTAR_SKIP_TRACKING_SAVE
	gangstar_tracking_save_guard();
#endif
#ifndef GANGSTAR_RELEASE_BUILD
    { void gangstar_script_census_install(void); gangstar_script_census_install(); }
#endif
	gangstar_native_startup_install();
	// Must run last: it only hooks functions whose prologue is still original.
	gangstar_native_profile_install();
#ifdef GANGSTAR_FUNC_TIMING
    // After every hook of the port: one that finds the timer in its place is not installed.
    { void gangstar_func_timing_install(void); gangstar_func_timing_install(); }
#endif
}
