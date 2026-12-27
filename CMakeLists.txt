cmake_minimum_required(VERSION 3.14)

if (NOT DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  message(FATAL_ERROR "Please define VITASDK env var to point to your SDK path or set CMAKE_TOOLCHAIN_FILE.")
endif ()

set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "Toolchain file")

project(so_loader C CXX)

include("${VITASDK}/share/vita.cmake" REQUIRED)

# Vita application configuration
set(VITA_APP_NAME "Gangstar Rio")
set(VITA_TITLEID "G4HM00001")
set(VITA_VPKNAME "gangstar_rio_wip")
set(VITA_VERSION "01.02")
set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12")

# Optional: used for "send" and "dump" targets
set(PSVITAIP "$ENV{PSVITAIP}" CACHE STRING "Optional Vita IP; deployment uses tools/vita_test.py")
set(PARSECOREPATH "$ENV{PARSECOREPATH}" CACHE STRING "vita-parse-core main.py")

# Game-specific definitions
set(DATA_PATH "ux0:/data/gangstarrio/")
set(SO_PATH "${DATA_PATH}libgl2jni.so")
add_definitions(-DDATA_PATH="${DATA_PATH}" -DSO_PATH="${SO_PATH}")

# Port type

option(USE_SCELIBC_IO "Use SceLibcBridge for IO and some other std functions" OFF)
if (USE_SCELIBC_IO)
  add_definitions(-DUSE_SCELIBC_IO)
endif()

set(SHADER_FORMAT "GLSL") # Preferred shader format (one of 'GLSL', 'CG', 'GXP')
if (${SHADER_FORMAT} STREQUAL "GLSL")
  add_definitions(-DUSE_GLSL_SHADERS)
elseif (${SHADER_FORMAT} STREQUAL "CG")
  add_definitions(-DUSE_CG_SHADERS)
elseif (${SHADER_FORMAT} STREQUAL "GXP")
  add_definitions(-DUSE_GXP_SHADERS)
else()
  message(FATAL_ERROR "SHADER_FORMAT option can only be one of: 'GLSL', 'CG', 'GXP'")
endif()

set(valid_dump_formats GLSL CG)
option(DUMP_COMPILED_SHADERS "When using GLSL or CG shader format, cache compiled shaders on disk" OFF)
if (DUMP_COMPILED_SHADERS)
  if (SHADER_FORMAT IN_LIST valid_dump_formats)
    add_definitions(-DDUMP_COMPILED_SHADERS)
  else()
    message(WARNING "DUMP_COMPILED_SHADERS has no effect for the chosen shader format ${SHADER_FORMAT}")
  endif()
endif()

option(GANGSTAR_RUNTIME_DIAGNOSTICS "Enable gameplay timing, sampled profiling and verbose logs" OFF)
option(GANGSTAR_STORAGE_TRACE "Measure slow physical reads, lock waits and I/O overlap" OFF)
option(GANGSTAR_STREAM_PREFETCH "Prepare queued lightmap bytes off the frame thread" ON)
option(GANGSTAR_MATERIAL_PREFETCH "Keep streamed material tasks pending during lightmap reads" ON)
if(GANGSTAR_MATERIAL_PREFETCH)
  if(NOT GANGSTAR_STREAM_PREFETCH)
    message(FATAL_ERROR "Material preparation requires stream preparation")
  endif()
  add_definitions(-DGANGSTAR_MATERIAL_PREFETCH)
endif()
if(GANGSTAR_STREAM_PREFETCH)
  add_definitions(-DGANGSTAR_STREAM_PREFETCH)
endif()
if(GANGSTAR_STORAGE_TRACE)
  if(NOT GANGSTAR_RUNTIME_DIAGNOSTICS)
    message(FATAL_ERROR "Storage trace requires runtime diagnostics")
  endif()
  add_definitions(-DGANGSTAR_STORAGE_TRACE)
endif()
if(NOT GANGSTAR_RUNTIME_DIAGNOSTICS)
  add_definitions(-DGANGSTAR_RELEASE_BUILD)
endif()

# Unique debug definition for loader's logging to not interfere with anything
if (GANGSTAR_RUNTIME_DIAGNOSTICS)
  add_definitions(-DDEBUG_SOLOADER)
  # Uncomment this for verbose FalsoJNI logging:
  #add_definitions(-DFALSOJNI_DEBUGLEVEL=0)
  # Uncomment this for OpenGL logging:
  #add_definitions(-DDEBUG_OPENGL)
  # Uncomment this for so_util logging:
  #add_definitions(-DSO_UTIL_VERBOSE=1)
  # Space-separated flags passed to vitaGL
  set(VITAGL_MAKE_FLAGS "SOFTFP_ABI=1 TEST=1 LOG_ERRORS=1")
else()
  # Space-separated flags passed to vitaGL
  set(VITAGL_MAKE_FLAGS "SOFTFP_ABI=1 NO_DEBUG=1")
endif()

# Reduce diagnostic overhead without disabling vitaGL argument validation.
option(GANGSTAR_PERFORMANCE_PROFILE "Quiet repeated diagnostics and optimize host bridge" OFF)
option(GANGSTAR_VITAGL_PROFILING "Report VitaGL draw and GPU-queue timing counters" OFF)
option(GANGSTAR_IO_PROFILE "Log slow guest file opens and reads" OFF)
option(GANGSTAR_HEAP_TRACE "Sample host allocations for short memory diagnostics" OFF)
option(GANGSTAR_GRAPHICS_DIAGNOSTICS "Enable expensive shader dumps and HUD/vertex tracing" OFF)
option(GANGSTAR_SHARED_ARCHIVE_CACHE "Cache read-only main/patch stdio and descriptor blocks across opens" ON)
option(GANGSTAR_WORLD_SOURCE_PREWARM "Preload all inventoried 512 world source mip chains during loading" OFF)
option(GANGSTAR_WORLD_TEXTURE_LOD "Use offline-inventoried static world texture mip candidates" OFF)

option(GANGSTAR_ALPHA_SUBIMAGE_OVERWRITE "Avoid preserving overwritten single-level alpha image bytes" OFF)
option(GANGSTAR_ETC1_RESERVE_MIPS "Reserve supported ETC1 mip chains on first additional mip upload" ON)
option(GANGSTAR_ETC1_OOM_FALLBACK "Keep a valid ETC1 mip prefix when a tail allocation fails" ON)
set(GANGSTAR_ARCHIVE_CACHE_MIB "16" CACHE STRING "Shared archive data cache size in MiB (16, 32 or 64)")
if(NOT GANGSTAR_ARCHIVE_CACHE_MIB MATCHES "^(16|32|64)$")
  message(FATAL_ERROR "GANGSTAR_ARCHIVE_CACHE_MIB must be 16, 32 or 64")
endif()
add_definitions(-DRIO_CACHE_MIB=${GANGSTAR_ARCHIVE_CACHE_MIB})
set(GANGSTAR_ARCHIVE_BLOCK_KIB "128" CACHE STRING "Shared archive cache block size in KiB")
if (NOT GANGSTAR_ARCHIVE_BLOCK_KIB MATCHES "^(32|64|128)$")
  message(FATAL_ERROR "GANGSTAR_ARCHIVE_BLOCK_KIB must be 32, 64 or 128")
endif()
add_definitions(-DRIO_CACHE_BLOCK_KIB=${GANGSTAR_ARCHIVE_BLOCK_KIB})
option(GANGSTAR_ARCHIVE_VIRTUAL_CURSOR "Defer physical read-cursor advances on private archive streams" OFF)
if(GANGSTAR_ARCHIVE_VIRTUAL_CURSOR)
  add_definitions(-DGANGSTAR_ARCHIVE_VIRTUAL_CURSOR)
endif()
option(GANGSTAR_ARCHIVE_READ_POSITION_CACHE "Avoid redundant position queries before private archive reads" OFF)
if(GANGSTAR_ARCHIVE_READ_POSITION_CACHE)
  add_definitions(-DGANGSTAR_ARCHIVE_READ_POSITION_CACHE)
endif()
option(GANGSTAR_ARCHIVE_POSITION_CACHE "Cache known position queries for unexposed archive FILE handles" OFF)
if (GANGSTAR_ARCHIVE_POSITION_CACHE)
  add_definitions(-DGANGSTAR_ARCHIVE_POSITION_CACHE)
endif()
option(GANGSTAR_AUDIO_HALF_CHUNKS "Test half-size chunks on verified four-buffer native IMA streams" OFF)
if (GANGSTAR_AUDIO_HALF_CHUNKS)
  add_definitions(-DGANGSTAR_AUDIO_HALF_CHUNKS)
endif()
option(GANGSTAR_NATIVE_IMA_FAST "Use verified native IMA block decoding with original engine stream state" OFF)
if (GANGSTAR_NATIVE_IMA_FAST)
  add_definitions(-DGANGSTAR_NATIVE_IMA_FAST)
endif()
option(GANGSTAR_NATIVE_ADPCM_VERIFY "Compare optimized native ADPCM blocks against original PCM without changing playback" OFF)
if (GANGSTAR_NATIVE_ADPCM_VERIFY)
  add_definitions(-DGANGSTAR_NATIVE_ADPCM_VERIFY)
endif()
option(GANGSTAR_AUDIO_SCOPED_PRIORITY "Use priority 160 during native emitter updates on worker 191" OFF)
if (GANGSTAR_AUDIO_SCOPED_PRIORITY)
  add_definitions(-DGANGSTAR_AUDIO_SCOPED_PRIORITY)
endif()
option(GANGSTAR_LOOSE_PATH_INDEX "Skip asset probes beneath pack roots proven absent at startup" OFF)
if (GANGSTAR_LOOSE_PATH_INDEX)
  add_definitions(-DGANGSTAR_LOOSE_PATH_INDEX)
endif()
option(GANGSTAR_LOOSE_IO_BUFFERING "Buffer ordinary game file reads and batched save writes" OFF)
if (GANGSTAR_LOOSE_IO_BUFFERING)
  add_definitions(-DGANGSTAR_LOOSE_IO_BUFFERING)
endif()
option(GANGSTAR_QUEUED_MUTEX "Queue contended Android mutex waiters instead of timer polling" OFF)
if (GANGSTAR_QUEUED_MUTEX)
  add_definitions(-DGANGSTAR_QUEUED_MUTEX)
endif()
option(GANGSTAR_UPLOAD_STAGES "Measure native ETC upload allocation and swizzle stages" OFF)
option(GANGSTAR_ASYNC_LOG "Write diagnostic records on a bounded background logger" OFF)
option(GANGSTAR_MEMORY_LOG "Hold diagnostics in RAM until explicit post-test export" OFF)
if(GANGSTAR_MEMORY_LOG)
  if(NOT GANGSTAR_ASYNC_LOG OR NOT GANGSTAR_RUNTIME_DIAGNOSTICS)
    message(FATAL_ERROR "Memory logging requires async logging and runtime diagnostics")
  endif()
  add_definitions(-DGANGSTAR_MEMORY_LOG)
endif()
if (GANGSTAR_ASYNC_LOG)
  add_definitions(-DGANGSTAR_ASYNC_LOG)
endif()
option(GANGSTAR_AUDIO_DIRECT_PATHS "Use separate direct archive indexes for emitter-update opens" OFF)
if(GANGSTAR_AUDIO_DIRECT_PATHS)
  add_definitions(-DGANGSTAR_AUDIO_DIRECT_PATHS)
endif()
option(GANGSTAR_DIRECT_ASSET_PATHS "Resolve original OBB paths through an in-memory metadata index" OFF)
if(GANGSTAR_AUDIO_DIRECT_PATHS AND NOT GANGSTAR_DIRECT_ASSET_PATHS)
  message(FATAL_ERROR "Audio direct paths require GANGSTAR_DIRECT_ASSET_PATHS")
endif()
option(GANGSTAR_TEXTURE_PREWARM "Queue selected world textures during streaming initialization" OFF)
option(GANGSTAR_TEXTURE_REF_CACHE "Retain bounded native refs for selected 512 world textures" OFF)
option(GANGSTAR_HIDE_TOUCH_BUTTONS "Hide touch control drawings without disabling HUD/input" OFF)
if (GANGSTAR_HIDE_TOUCH_BUTTONS)
  add_definitions(-DGANGSTAR_HIDE_TOUCH_BUTTONS)
endif()
set(GANGSTAR_TEXTURE_LOD_EDGE "1024" CACHE STRING "Reduced world texture edge (512 or 1024)")
if (NOT GANGSTAR_TEXTURE_LOD_EDGE STREQUAL "512" AND NOT GANGSTAR_TEXTURE_LOD_EDGE STREQUAL "1024")
  message(FATAL_ERROR "GANGSTAR_TEXTURE_LOD_EDGE must be 512 or 1024")
endif()
add_definitions(-DGANGSTAR_TEXTURE_LOD_EDGE=${GANGSTAR_TEXTURE_LOD_EDGE})
option(GANGSTAR_SMALL_LIGHTMAPS "Use retained lower DDS mips for verified large world lightmaps" OFF)
option(GANGSTAR_CAR_TEXTURE_LOD "Use existing 1024 mips for eight cop/basic-car textures, including worker loads" ${GANGSTAR_SMALL_LIGHTMAPS})
set(GANGSTAR_PEDESTRIAN_TEXTURE_EDGE "512" CACHE STRING "Pedestrian DDS source edge: engine skips its top mip, so 512 source becomes 256 GPU")
option(GANGSTAR_PEDESTRIAN_NEAR_MIPS "Use biased trilinear mips only for the 512 pedestrian atlas" OFF)
if (GANGSTAR_PEDESTRIAN_NEAR_MIPS)
  add_definitions(-DGANGSTAR_PEDESTRIAN_NEAR_MIPS)
endif()
if (NOT GANGSTAR_PEDESTRIAN_TEXTURE_EDGE MATCHES "^(0|256|512|1024)$")
  message(FATAL_ERROR "GANGSTAR_PEDESTRIAN_TEXTURE_EDGE must be 0, 256, 512 or 1024")
endif()
if (NOT GANGSTAR_PEDESTRIAN_TEXTURE_EDGE STREQUAL "0")
  if (NOT GANGSTAR_SMALL_LIGHTMAPS)
    message(FATAL_ERROR "Pedestrian texture mip selection requires source reduction")
  endif()
  add_definitions(-DGANGSTAR_PEDESTRIAN_TEXTURE_EDGE=${GANGSTAR_PEDESTRIAN_TEXTURE_EDGE})
endif()
option(GANGSTAR_NATIVE_STARTUP_PROFILE "Time verified native script-loading methods" OFF)
option(GANGSTAR_DETAILED_RENDER_PROFILE "Enable detailed native renderer and GL timing hooks" OFF)
if(GANGSTAR_DETAILED_RENDER_PROFILE)
  add_definitions(-DGANGSTAR_DETAILED_RENDER_PROFILE)
endif()
option(GANGSTAR_ARCHIVE_ROUTE_CACHE "Cache successful immutable archive dispatch routes" OFF)
if(GANGSTAR_AUDIO_DIRECT_PATHS AND NOT GANGSTAR_ARCHIVE_ROUTE_CACHE)
  message(FATAL_ERROR "Audio direct paths require GANGSTAR_ARCHIVE_ROUTE_CACHE")
endif()
option(GANGSTAR_PAK_NAME_LOOKUP "Avoid heap allocation in verified Rio pak name lookup" OFF)
if (GANGSTAR_WORLD_SOURCE_PREWARM)
  if (NOT GANGSTAR_WORLD_TEXTURE_LOD OR NOT GANGSTAR_TEXTURE_PREWARM OR NOT GANGSTAR_TEXTURE_REF_CACHE)
    message(FATAL_ERROR "World source prewarm requires world512 policy and native texture prewarm/ref cache")
  endif()
  add_definitions(-DGANGSTAR_WORLD_SOURCE_PREWARM)
endif()
if (GANGSTAR_WORLD_TEXTURE_LOD)
  if (NOT GANGSTAR_SMALL_LIGHTMAPS OR NOT GANGSTAR_TEXTURE_LOD_EDGE STREQUAL "512")
    message(FATAL_ERROR "Whole-world texture LOD requires source reduction and 512 edge")
  endif()
  add_definitions(-DGANGSTAR_WORLD_TEXTURE_LOD)
endif()
if (GANGSTAR_CAR_TEXTURE_LOD)
  if (NOT GANGSTAR_SMALL_LIGHTMAPS)
    message(FATAL_ERROR "Car texture mip selection requires source reduction")
  endif()
  add_definitions(-DGANGSTAR_CAR_TEXTURE_LOD)
endif()
if (GANGSTAR_DIRECT_ASSET_PATHS)
  if (NOT GANGSTAR_ARCHIVE_ROUTE_CACHE OR NOT GANGSTAR_NATIVE_STARTUP_PROFILE)
    message(FATAL_ERROR "Direct asset paths require archive routing and native profiling")
  endif()
  add_definitions(-DGANGSTAR_DIRECT_ASSET_PATHS)
endif()
if (GANGSTAR_TEXTURE_PREWARM)
  if (NOT GANGSTAR_TEXTURE_REF_CACHE)
    message(FATAL_ERROR "Texture prewarm requires native texture ref cache")
  endif()
  add_definitions(-DGANGSTAR_TEXTURE_PREWARM)
endif()
if (GANGSTAR_TEXTURE_REF_CACHE)
  if (NOT GANGSTAR_NATIVE_STARTUP_PROFILE OR NOT GANGSTAR_SMALL_LIGHTMAPS OR NOT GANGSTAR_TEXTURE_LOD_EDGE STREQUAL "512")
    message(FATAL_ERROR "Texture ref cache requires native profiling and 512 texture edge")
  endif()
  add_definitions(-DGANGSTAR_TEXTURE_REF_CACHE)
endif()
if (GANGSTAR_SMALL_LIGHTMAPS)
  if (NOT GANGSTAR_NATIVE_STARTUP_PROFILE)
    message(FATAL_ERROR "Small lightmaps require GANGSTAR_NATIVE_STARTUP_PROFILE=ON")
  endif()
  add_definitions(-DGANGSTAR_SMALL_LIGHTMAPS)
endif()
if(GANGSTAR_STREAM_PREFETCH AND (NOT GANGSTAR_SMALL_LIGHTMAPS OR NOT GANGSTAR_NATIVE_STARTUP_PROFILE))
  message(FATAL_ERROR "Stream preparation requires source lightmap caching and native hooks")
endif()
if (GANGSTAR_PAK_NAME_LOOKUP)
  if (NOT GANGSTAR_NATIVE_STARTUP_PROFILE)
    message(FATAL_ERROR "Pak name lookup requires GANGSTAR_NATIVE_STARTUP_PROFILE=ON")
  endif()
  add_definitions(-DGANGSTAR_PAK_NAME_LOOKUP)
endif()
if (GANGSTAR_ARCHIVE_ROUTE_CACHE)
  if (NOT GANGSTAR_NATIVE_STARTUP_PROFILE)
    message(FATAL_ERROR "Archive route cache requires GANGSTAR_NATIVE_STARTUP_PROFILE=ON")
  endif()
  add_definitions(-DGANGSTAR_ARCHIVE_ROUTE_CACHE)
endif()
if (GANGSTAR_NATIVE_STARTUP_PROFILE)
  add_definitions(-DGANGSTAR_NATIVE_STARTUP_PROFILE)
endif()
option(GANGSTAR_SHADER_WARMUP "Record successful GLSL pairs and warm them before engine startup" ON)
if (NOT GANGSTAR_SHADER_WARMUP)
  add_definitions(-DGANGSTAR_DISABLE_SHADER_WARMUP)
endif()
if (NOT GANGSTAR_SHARED_ARCHIVE_CACHE)
  add_definitions(-DGANGSTAR_DISABLE_ARCHIVE_CACHE)
endif()
if (GANGSTAR_GRAPHICS_DIAGNOSTICS)
  add_definitions(-DGANGSTAR_GRAPHICS_DIAGNOSTICS)
endif()
option(GANGSTAR_VITAGL_WVP_ON_GPU "Move fixed-function world-view-projection work to the GPU" OFF)
option(GANGSTAR_VITAGL_NO_TILE_CLIPPER "Trade GPU work for lower CPU scissor/tile clipping overhead" OFF)
option(GANGSTAR_VITAGL_SKIP_ERROR_HANDLING "Skip VitaGL validation/error checks for performance" ON)
option(GANGSTAR_VITAGL_SAFE_DRAW_SPEEDHACK "Allow direct GPU reads of large client vertex buffers (experimental DRAW_SPEEDHACK=2)" OFF)
option(GANGSTAR_VITAGL_SAMPLERS_SPEEDHACK "Experiment with dense shader sampler resolution" OFF)
option(GANGSTAR_VITAGL_TEXTURE_UPLOADS_SPEEDHACK "Experiment with direct compressed texture transfer sources" OFF)
option(GANGSTAR_VITAGL_NO_DMAC "Use CPU copies instead of sceDmacMemcpy in VitaGL" OFF)
option(GANGSTAR_NATIVE_PROFILER "Diagnostic: time ~2500 engine functions on the main thread; report the slowest in frames over 50 ms and steady per-frame averages (needs RUNTIME_DIAGNOSTICS)" OFF)
if (GANGSTAR_NATIVE_PROFILER)
  add_definitions(-DGANGSTAR_NATIVE_PROFILER)
  # The hook table is derived from the game binary, so it is generated here
  # instead of being committed. Regenerated when the library or script changes.
  set(RIO_PROFILE_SO "${CMAKE_SOURCE_DIR}/../work/libgl2jni.so" CACHE FILEPATH
    "libgl2jni.so the native profiler hook table is generated from")
  if (NOT EXISTS "${RIO_PROFILE_SO}")
    message(FATAL_ERROR "GANGSTAR_NATIVE_PROFILER needs the game library: ${RIO_PROFILE_SO} not found "
      "(set RIO_PROFILE_SO to its path)")
  endif()
  set(RIO_PROFILE_GEN_DIR "${CMAKE_SOURCE_DIR}/work/generated")
  add_custom_command(
    OUTPUT "${RIO_PROFILE_GEN_DIR}/gangstar_native_profile_sites.h"
           "${RIO_PROFILE_GEN_DIR}/native_profile_sites.txt"
    COMMAND python3 "${CMAKE_SOURCE_DIR}/tools/generate_native_profile_sites.py"
            "${RIO_PROFILE_SO}" "${RIO_PROFILE_GEN_DIR}"
    DEPENDS "${RIO_PROFILE_SO}" "${CMAKE_SOURCE_DIR}/tools/generate_native_profile_sites.py"
    COMMENT "Generating native profiler hook table from libgl2jni.so")
  include_directories("${RIO_PROFILE_GEN_DIR}")
endif()
option(GANGSTAR_TEXTURE_HOT_CACHE "Keep re-opened plain archive textures (district reflect/tile atlases) in a bounded RAM cache" ON)
if (GANGSTAR_TEXTURE_HOT_CACHE)
  if (NOT GANGSTAR_SMALL_LIGHTMAPS OR NOT GANGSTAR_NATIVE_STARTUP_PROFILE)
    message(FATAL_ERROR "GANGSTAR_TEXTURE_HOT_CACHE needs GANGSTAR_SMALL_LIGHTMAPS and GANGSTAR_NATIVE_STARTUP_PROFILE")
  endif()
  add_definitions(-DGANGSTAR_TEXTURE_HOT_CACHE)
endif()
option(GANGSTAR_TEXTURE_HOT_PRELOAD "Load the generated district texture list (24.5 MiB) into the reload cache on the world loading screen" ON)
if (GANGSTAR_TEXTURE_HOT_PRELOAD AND GANGSTAR_TEXTURE_HOT_CACHE)
  add_definitions(-DGANGSTAR_TEXTURE_HOT_PRELOAD)
endif()
option(GANGSTAR_GPU_SKINNING "Add GPU-skinning inputs to the character shaders so the engine skins them on the GPU" OFF)
option(GANGSTAR_SCENE_TRANSFORM "Build scene local transforms directly without temporary matrices" OFF)
option(GANGSTAR_UDIV_VFP "Use exact double division for the Android uint32 quotient helper" OFF)
option(GANGSTAR_UDIVMOD_VFP "Also replace the combined unsigned quotient/remainder helper" OFF)
if (GANGSTAR_UDIVMOD_VFP)
  if (NOT GANGSTAR_UDIV_VFP)
    message(FATAL_ERROR "Combined quotient/remainder requires GANGSTAR_UDIV_VFP")
  endif()
  add_definitions(-DGANGSTAR_UDIVMOD_VFP)
endif()
if (GANGSTAR_UDIV_VFP)
  add_definitions(-DGANGSTAR_UDIV_VFP)
endif()
if (GANGSTAR_SCENE_TRANSFORM)
  add_definitions(-DGANGSTAR_SCENE_TRANSFORM)
endif()
if (GANGSTAR_GPU_SKINNING)
  add_definitions(-DGANGSTAR_GPU_SKINNING)
endif()
option(GANGSTAR_ATLAS_STREAMING "Give world atlases a placeholder of their own small mips and load the full chain on a worker (needs GANGSTAR_TEXTURE_HOT_CACHE)" OFF)
if (GANGSTAR_ATLAS_STREAMING)
  if (NOT GANGSTAR_TEXTURE_HOT_CACHE)
    message(FATAL_ERROR "GANGSTAR_ATLAS_STREAMING requires GANGSTAR_TEXTURE_HOT_CACHE")
  endif()
  add_definitions(-DGANGSTAR_ATLAS_STREAMING)
endif()
option(GANGSTAR_LOD_REPORT "Log the phone profiles' LOD overrides and the object LOD table once (diagnostic)" OFF)
if (GANGSTAR_LOD_REPORT)
  add_definitions(-DGANGSTAR_LOD_REPORT)
endif()
option(GANGSTAR_RELEASE_PERF_LOG "Release builds log one FPS line every 5 seconds (RIO_PERF_RELEASE)" OFF)
if (GANGSTAR_RELEASE_PERF_LOG)
  add_definitions(-DGANGSTAR_RELEASE_PERF_LOG)
endif()
option(GANGSTAR_STATIC_QUERY_MEMO "Reuse static collision KD-tree queries while an object stays inside a slightly enlarged box" OFF)
if (GANGSTAR_STATIC_QUERY_MEMO)
  add_definitions(-DGANGSTAR_STATIC_QUERY_MEMO)
endif()
option(GANGSTAR_FAST_SMALL_MEMCPY "Copy 128 bytes or less inline instead of through sceClibMemcpy for the game library's memcpy" OFF)
if (GANGSTAR_FAST_SMALL_MEMCPY)
  add_definitions(-DGANGSTAR_FAST_SMALL_MEMCPY)
endif()
option(GANGSTAR_MATERIAL_CLONE_REUSE "Keep the batch material clone in setMaterial when a dirty material is byte-identical to it" OFF)
if (GANGSTAR_MATERIAL_CLONE_REUSE)
  add_definitions(-DGANGSTAR_MATERIAL_CLONE_REUSE)
endif()
option(GANGSTAR_SAVE_WRITER "Write save files from a background thread instead of the game thread" OFF)
if (GANGSTAR_SAVE_WRITER)
  add_definitions(-DGANGSTAR_SAVE_WRITER)
endif()
option(GANGSTAR_MODEL_PREREAD "Loading threads read model files before locking the model list" OFF)
if (GANGSTAR_MODEL_PREREAD)
  add_definitions(-DGANGSTAR_MODEL_PREREAD)
endif()
option(GANGSTAR_RECLAIM_NO_WAIT "Free unused models later instead of waiting for a loading thread" OFF)
if (GANGSTAR_RECLAIM_NO_WAIT)
  add_definitions(-DGANGSTAR_RECLAIM_NO_WAIT)
endif()
option(GANGSTAR_NAME_INDEX "Find game objects by name through an index instead of walking the engine's lists" OFF)
if (GANGSTAR_NAME_INDEX)
  add_definitions(-DGANGSTAR_NAME_INDEX)
endif()
option(GANGSTAR_NAME_INDEX_CHECK "Test only: compare every name index answer with the engine's list walk" OFF)
if (GANGSTAR_NAME_INDEX_CHECK)
  add_definitions(-DGANGSTAR_NAME_INDEX_CHECK)
endif()
option(GANGSTAR_FIND_RANDOM_THROTTLE "Retry an ObjectFindRandom script command that found nothing every 200 ms instead of every frame" OFF)
if (GANGSTAR_FIND_RANDOM_THROTTLE)
  add_definitions(-DGANGSTAR_FIND_RANDOM_THROTTLE)
endif()
option(GANGSTAR_SCRIPT_PACING "Hold script commands to the next frame once scripts used 10 ms in a frame (spreads mission spawn bursts)" OFF)
if (GANGSTAR_SCRIPT_PACING)
  add_definitions(-DGANGSTAR_SCRIPT_PACING)
endif()
option(GANGSTAR_HEIGHT_MEMO "Reuse identical PhysicAttributes::SetHeightAttributes results for unchanged slots" OFF)
if (GANGSTAR_HEIGHT_MEMO)
  add_definitions(-DGANGSTAR_HEIGHT_MEMO)
endif()
option(GANGSTAR_GPU_SKIN_LIT "Also GPU-skin the lit shader shared with unskinned meshes (needs GANGSTAR_GPU_SKINNING)" OFF)
if (GANGSTAR_GPU_SKIN_LIT)
  if (NOT GANGSTAR_GPU_SKINNING)
    message(FATAL_ERROR "GANGSTAR_GPU_SKIN_LIT requires GANGSTAR_GPU_SKINNING")
  endif()
  add_definitions(-DGANGSTAR_GPU_SKIN_LIT)
endif()
option(GANGSTAR_REPEAT_CENSUS "Diagnostic: count repeated engine calls per frame and log GPU-skinning availability checks" OFF)
if (GANGSTAR_REPEAT_CENSUS)
  if (GANGSTAR_NATIVE_PROFILER)
    # The profiler's generated sites include functions the census hooks.
    message(FATAL_ERROR "GANGSTAR_REPEAT_CENSUS cannot be combined with GANGSTAR_NATIVE_PROFILER")
  endif()
  add_definitions(-DGANGSTAR_REPEAT_CENSUS)
endif()
option(GANGSTAR_GL_CENSUS "Diagnostic: count the game's GL calls per function and thread (needs RUNTIME_DIAGNOSTICS)" OFF)
if (GANGSTAR_GL_CENSUS)
  add_definitions(-DGANGSTAR_GL_CENSUS)
endif()
option(GANGSTAR_DIRECT_ATOMICS "Replace the engine's libgcc __sync add/sub/compare-and-swap helpers with direct ldrex/strex versions" ON)
if (GANGSTAR_DIRECT_ATOMICS)
  add_definitions(-DGANGSTAR_DIRECT_ATOMICS)
endif()
option(GANGSTAR_REFCOUNT_ATOMICS "Refcount ordering for the direct atomic helpers: drop barriers refcounting does not need (needs GANGSTAR_DIRECT_ATOMICS)" OFF)
if (GANGSTAR_REFCOUNT_ATOMICS)
  if (NOT GANGSTAR_DIRECT_ATOMICS)
    message(FATAL_ERROR "GANGSTAR_REFCOUNT_ATOMICS requires GANGSTAR_DIRECT_ATOMICS")
  endif()
  add_definitions(-DGANGSTAR_REFCOUNT_ATOMICS)
endif()
option(GANGSTAR_NEON_VERTEX_XFORM "Replace the engine's scalar position-transform loop in overrideVertexStreams with a vectorised one" ON)
if (GANGSTAR_NEON_VERTEX_XFORM)
  add_definitions(-DGANGSTAR_NEON_VERTEX_XFORM)
endif()
option(GANGSTAR_NEON_MORPH "Replace the engine's scalar morph-target blend loops (setWeightedVertex, CMorphingMesh::morph) with vectorised ones" ON)
if (GANGSTAR_NEON_MORPH)
  add_definitions(-DGANGSTAR_NEON_MORPH)
endif()
option(GANGSTAR_NEON_MATRIX "Replace the engine's scalar CMatrix4Base<float>::mult34 with a vectorised version" ON)
if (GANGSTAR_NEON_MATRIX)
  add_definitions(-DGANGSTAR_NEON_MATRIX)
endif()
option(GANGSTAR_SKIP_TRACKING_SAVE "Skip Gameloft analytics (glot) tracking-file writes to the memory card" ON)
if (GANGSTAR_SKIP_TRACKING_SAVE)
  add_definitions(-DGANGSTAR_SKIP_TRACKING_SAVE)
endif()
set(GANGSTAR_HOST_OPT_LEVEL "2" CACHE STRING "Host bridge optimization level for performance profile (2 or 3)")
if (GANGSTAR_PERFORMANCE_PROFILE)
  if (NOT GANGSTAR_HOST_OPT_LEVEL MATCHES "^[23]$")
    message(FATAL_ERROR "GANGSTAR_HOST_OPT_LEVEL must be 2 or 3")
  endif()
  add_definitions(-DGANGSTAR_QUIET_DIAGNOSTICS)
  set(VITAGL_MAKE_FLAGS "SOFTFP_ABI=1")
endif()
if (GANGSTAR_VITAGL_WVP_ON_GPU)
  set(VITAGL_MAKE_FLAGS "${VITAGL_MAKE_FLAGS} HAVE_WVP_ON_GPU=1")
endif()
if (GANGSTAR_VITAGL_NO_TILE_CLIPPER)
  set(VITAGL_MAKE_FLAGS "${VITAGL_MAKE_FLAGS} NO_TILE_CLIPPER=1")
endif()
if (GANGSTAR_VITAGL_SKIP_ERROR_HANDLING)
  set(VITAGL_MAKE_FLAGS "${VITAGL_MAKE_FLAGS} NO_DEBUG=1")
endif()
if (GANGSTAR_VITAGL_SAFE_DRAW_SPEEDHACK)
  set(VITAGL_MAKE_FLAGS "${VITAGL_MAKE_FLAGS} DRAW_SPEEDHACK=2")
endif()
if (GANGSTAR_VITAGL_NO_DMAC)
  set(VITAGL_MAKE_FLAGS "${VITAGL_MAKE_FLAGS} NO_DMAC=1")
endif()
if (GANGSTAR_IO_PROFILE)
  add_definitions(-DGANGSTAR_IO_PROFILE)
endif()
if (GANGSTAR_VITAGL_PROFILING)
  set(VITAGL_MAKE_FLAGS "${VITAGL_MAKE_FLAGS} HAVE_PROFILING=1")
endif()

# makes sincos, sincosf, etc. visible
add_definitions(-D_GNU_SOURCE -D__POSIX_VISIBLE=999999)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -mfloat-abi=softfp -std=gnu11 -Wno-deprecated")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wl,-q -mfloat-abi=softfp -std=gnu++20 -Wno-write-strings -Wno-psabi")

if (GANGSTAR_PERFORMANCE_PROFILE)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O${GANGSTAR_HOST_OPT_LEVEL}")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O${GANGSTAR_HOST_OPT_LEVEL}")
    # The Vita Debug configuration appends -O0 after these global flags.
    # Keep its DEBUG definitions/assertions, but put the selected level last.
    string(APPEND CMAKE_C_FLAGS_DEBUG " -O${GANGSTAR_HOST_OPT_LEVEL}")
    string(APPEND CMAKE_CXX_FLAGS_DEBUG " -O${GANGSTAR_HOST_OPT_LEVEL}")
elseif (CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O1 -g3")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O1 -g3")
else ()
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O3 -g0 -ffast-math")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -g0 -ffast-math")
endif()

set(SOURCES
    source/gangstar_storage_trace.c
    source/gangstar_stream_prefetch.c
    source/main.c
    source/gangstar_platform.c
    source/gangstar_platform_data.c
    source/gangstar_library_policy.c
    source/gangstar_dynlink.c
    source/dynlib.c
    source/gangstar_jni_tables.c
    source/gangstar_perf.c
    source/gangstar_java.c
    source/gangstar_save_identity.c
    source/gangstar_iap_offline.c
    source/gangstar_jni_strings.c
    source/gangstar_trophies.c
    source/gangstar_controls.c
    source/gangstar_audio_output.c
    source/gangstar_archive_cache.c
    source/gangstar_audio_probe.c
    source/gangstar_file_names.c
    source/gangstar_loose_index.c
    source/gangstar_archive_io.c
    source/gangstar_render_sample.c
    source/gangstar_texture_lod.c
    source/gangstar_pedestrian_mips.c
    source/gangstar_texture_hot.c
    source/gangstar_memory_relief.c
    source/gangstar_lightmap_pool.c
    source/gangstar_spawn_gc.c
    source/gangstar_matrix.c
    source/gangstar_scene_transform.c
    source/gangstar_udiv_vfp.c
    source/gangstar_vertex_xform.c
    source/gangstar_morph_neon.c
    source/gangstar_atomics.c
    source/gangstar_gl_census.c
    source/gangstar_glq.c
    source/gangstar_repeat_census.c
    source/gangstar_script_trace.c
    source/gangstar_script_pace.c
    source/gangstar_static_query.c
    source/gangstar_memcpy.c
    source/gangstar_find_random.c
    source/gangstar_name_index.c
    source/gangstar_reclaim.c
    source/gangstar_model_preread.c
    source/gangstar_save_writer.c
    source/gangstar_stdio_lock.c
    source/gangstar_gpu_skin.c
    source/gangstar_gpu_skin_batch.c
    source/gangstar_atlas_stream.c
    source/gangstar_height_memo.c
    source/gangstar_sky_timing.c
    source/gangstar_func_timing.c
    source/gangstar_skin_neon.c
    source/gangstar_fork.c
    source/gangstar_pose_split.c
    source/gangstar_object_collect.c
    source/gangstar_static_buffers.c
    source/gangstar_freeze_note.c
    source/gangstar_hidden_check.c
    source/gangstar_occlusion.c
    source/gangstar_sky_view.c
    source/gangstar_text_cache.c
    source/gangstar_anim_walk.c
    source/gangstar_material_copy.c
    source/gangstar_kept_lists.c
    source/gangstar_ab.c
    source/gangstar_gpu_time.c
    source/gangstar_test_spot.c
    source/gangstar_physics_walk.c
    source/gangstar_script_census.c
    source/gangstar_spill_pool.c
    source/gangstar_asset_perf.c
    source/gangstar_wait_perf.c
    source/gangstar_native_startup.c
    source/gangstar_native_profile.c
    source/gangstar_shader_warmup.c
    source/gangstar_capture.c
    source/patch.c
    source/reimpl/bits/_ctype.c
    source/reimpl/errno.c
    source/reimpl/io.c
    source/reimpl/log.c
    source/reimpl/mem.c
    source/gangstar_mutex.c
    source/reimpl/pthr.c
    source/reimpl/sys.c
    source/reimpl/time64.c
    source/utils/dialog.c
    source/utils/glutil.c
    source/utils/init.c
    source/utils/logger.c
    source/utils/settings.c
    source/utils/utils.c
    lib/falso_jni/FalsoJNI.c
    lib/falso_jni/FalsoJNI_ImplBridge.c
    lib/falso_jni/FalsoJNI_Logger.c
    lib/falso_jni/converter.c
    lib/sha1/sha1.c
    lib/fios/fios.c
    lib/so_util/so_util.c)

list(APPEND SOURCES
  source/reimpl/asset_manager.cpp
  source/reimpl/controls.c
  source/reimpl/controls.h)

add_library(rio_adpcm STATIC source/gangstar_adpcm.c source/gangstar_adpcm_stream.c)
target_compile_options(rio_adpcm PRIVATE -O3)
add_executable(${CMAKE_PROJECT_NAME} ${SOURCES})
if (GANGSTAR_NATIVE_PROFILER)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE "${RIO_PROFILE_GEN_DIR}/gangstar_native_profile_sites.h")
endif()
target_link_libraries(${CMAKE_PROJECT_NAME} rio_adpcm)
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE
  "-Wl,--wrap=sceAudioOutOpenPort,--wrap=sceAudioOutSetConfig,--wrap=sceAudioOutOutput")


if(GANGSTAR_HEAP_TRACE)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE source/gangstar_heap_wrap.c)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_HEAP_TRACE)
  target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "-Wl,--wrap=malloc,--wrap=calloc,--wrap=memalign,--wrap=realloc,--wrap=free,--wrap=_malloc_r,--wrap=_calloc_r,--wrap=_memalign_r,--wrap=_realloc_r,--wrap=_free_r")
endif()

add_subdirectory(lib/libc_bridge)
add_dependencies(${CMAKE_PROJECT_NAME} SceLibcBridge)


# VitaGL built from lib/vitagl via its own Makefile.
# Made this way so that testing quick adjustments to VitaGL is possible,
# as well as changing build flags in a fast and efficient way.
# Gangstar mixes interleaved positions/normals with separate UV streams.
# The default packing heuristic only checks the first two client attributes.
# Strict draw compliance validates each stream instead of reusing stream zero.
if (GANGSTAR_ALPHA_SUBIMAGE_OVERWRITE)
  string(APPEND VITAGL_MAKE_FLAGS " ALPHA_SUBIMAGE_OVERWRITE=1")
endif()
if (GANGSTAR_ETC1_RESERVE_MIPS)
  string(APPEND VITAGL_MAKE_FLAGS " ETC1_RESERVE_MIPS=1")
endif()
if (GANGSTAR_ETC1_OOM_FALLBACK)
  string(APPEND VITAGL_MAKE_FLAGS " ETC1_OOM_FALLBACK=1")
endif()
if (GANGSTAR_UPLOAD_STAGES)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_UPLOAD_STAGES)
  string(APPEND VITAGL_MAKE_FLAGS " UPLOAD_STAGES=1")
endif()
option(GANGSTAR_VERTEX_TRACE "Enable on-demand single-frame vertex and texture metadata tracing" OFF)
if(GANGSTAR_VERTEX_TRACE)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_VERTEX_TRACE)
endif()
option(GANGSTAR_VITAGL_FULL_DRAW_SPEEDHACK "Use tested direct vertex reads with selective snapshots" ON)
option(GANGSTAR_SELECTIVE_VERTEX_COPY "Snapshot native temporary vertex streams while retaining full draw speedhack elsewhere" ON)
if(GANGSTAR_SELECTIVE_VERTEX_COPY)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE source/gangstar_vertex_scratch.c)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_SELECTIVE_VERTEX_COPY)
  if(NOT GANGSTAR_VITAGL_FULL_DRAW_SPEEDHACK)
    message(FATAL_ERROR "Selective snapshots require DRAW_SPEEDHACK=1")
  endif()
  string(APPEND VITAGL_MAKE_FLAGS " RIO_SELECTIVE_VERTEX_COPY=1")
  if(GANGSTAR_RUNTIME_DIAGNOSTICS)
    string(APPEND VITAGL_MAKE_FLAGS " RIO_SNAPSHOT_DIAG=1")
  endif()
option(GANGSTAR_GL_QUEUE "Run the game's GL calls on a worker thread on another core" OFF)
if (GANGSTAR_GL_QUEUE)
  if (GANGSTAR_GRAPHICS_DIAGNOSTICS OR GANGSTAR_VERTEX_TRACE OR GANGSTAR_GL_CENSUS)
    message(FATAL_ERROR "GANGSTAR_GL_QUEUE cannot be combined with GL tracing diagnostics or the GL census")
  endif()
  if (NOT GANGSTAR_SELECTIVE_VERTEX_COPY)
    message(FATAL_ERROR "GANGSTAR_GL_QUEUE needs GANGSTAR_SELECTIVE_VERTEX_COPY (temporary vertex classification)")
  endif()
  add_definitions(-DGANGSTAR_GL_QUEUE)
  option(GANGSTAR_GL_QUEUE_VERIFY "Check that vertices queued without a copy are unchanged when drawn" OFF)
  if (GANGSTAR_GL_QUEUE_VERIFY)
    add_definitions(-DGLQ_VERIFY)
  endif()
  option(GANGSTAR_GL_QUEUE_COMPARE "Switch between queue setups every second and log frame times and what the queue did" OFF)
  if (GANGSTAR_GL_QUEUE_COMPARE)
    add_definitions(-DGLQ_COMPARE)
  endif()
  if (GANGSTAR_VITAGL_SKIP_ERROR_HANDLING)
    add_definitions(-DGLQ_ERRORS_DISABLED)
  endif()
endif()
endif()
option(GANGSTAR_VITAGL_STORE_DEPTH_STENCIL "Preserve depth and stencil across rendering scenes" ON)
if(GANGSTAR_VITAGL_STORE_DEPTH_STENCIL)
  string(APPEND VITAGL_MAKE_FLAGS " STORE_DEPTH_STENCIL=1")
endif()
if(GANGSTAR_VITAGL_FULL_DRAW_SPEEDHACK)
  if(GANGSTAR_VITAGL_SAFE_DRAW_SPEEDHACK)
    message(FATAL_ERROR "Choose either full DRAW_SPEEDHACK=1 or large-buffer DRAW_SPEEDHACK=2")
  endif()
  string(APPEND VITAGL_MAKE_FLAGS " DRAW_SPEEDHACK=1")
endif()
option(GANGSTAR_VITAGL_CIRCULAR_POOL_SPEEDHACK "Experiment with one wrapping temporary GPU buffer" OFF)
if(GANGSTAR_VITAGL_CIRCULAR_POOL_SPEEDHACK)
  string(APPEND VITAGL_MAKE_FLAGS " CIRCULAR_POOL_SPEEDHACK=1")
endif()
option(GANGSTAR_VITAGL_INDICES_DRAW_SPEEDHACK "Experiment with direct client index reads" OFF)
if(GANGSTAR_VITAGL_INDICES_DRAW_SPEEDHACK)
  string(APPEND VITAGL_MAKE_FLAGS " INDICES_DRAW_SPEEDHACK=1")
endif()
if(GANGSTAR_VITAGL_SAMPLERS_SPEEDHACK)
  string(APPEND VITAGL_MAKE_FLAGS " SAMPLERS_SPEEDHACK=1")
endif()
if(GANGSTAR_VITAGL_TEXTURE_UPLOADS_SPEEDHACK)
  string(APPEND VITAGL_MAKE_FLAGS " TEXTURE_UPLOADS_SPEEDHACK=1")
endif()
option(GANGSTAR_VITAGL_BUFFERS_SPEEDHACK "Use tested in-place VBO updates" ON)
if(GANGSTAR_VITAGL_BUFFERS_SPEEDHACK)
  string(APPEND VITAGL_MAKE_FLAGS " BUFFERS_SPEEDHACK=1")
endif()
option(GANGSTAR_VITAGL_MATH_SPEEDHACK "Use VitaGL fast matrix transforms" ON)
if(GANGSTAR_VITAGL_MATH_SPEEDHACK)
  string(APPEND VITAGL_MAKE_FLAGS " MATH_SPEEDHACK=1")
endif()
option(GANGSTAR_DIRECT_DEVICE_MODEL "Answer AndroidGetDeviceModel natively instead of a JNI round trip after every draw call" ON)
if(GANGSTAR_DIRECT_DEVICE_MODEL)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_DIRECT_DEVICE_MODEL)
endif()
option(GANGSTAR_VITA_PERF_PROFILE "Read optional perf.cfg overrides for the game's phone performance profile (no built-in changes)" ON)
if(GANGSTAR_VITA_PERF_PROFILE)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_VITA_PERF_PROFILE)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE source/gangstar_vita_profile.c)
endif()
option(GANGSTAR_FRAME_CAP_30 "Present at a steady 30 fps (vsync every second vblank) instead of a variable 25-60 fps" OFF)
if(GANGSTAR_FRAME_CAP_30)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_FRAME_CAP_30)
endif()
option(GANGSTAR_VERTEX_CPU_POOLS "Give temporary vertex buffers enough CPU-side pool capacity" ON)
if(GANGSTAR_VERTEX_CPU_POOLS)
  target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GANGSTAR_VERTEX_CPU_POOLS)
endif()
option(GANGSTAR_VERTEX_RANGE_COPY "Trim unused client vertex prefixes in indexed triangle draws" ON)
if(GANGSTAR_VERTEX_RANGE_COPY)
  string(APPEND VITAGL_MAKE_FLAGS " RIO_VERTEX_RANGE_COPY=1")
endif()
option(GANGSTAR_SKY_TIMING "Diagnostic: log the release cost of the sky render and batch vertex bakes" OFF)
if (GANGSTAR_SKY_TIMING)
  add_definitions(-DGANGSTAR_SKY_TIMING)
endif()
option(GANGSTAR_FUNC_TIMING "Diagnostic: log the release cost of the main engine functions" OFF)
if (GANGSTAR_FUNC_TIMING)
  add_definitions(-DGANGSTAR_FUNC_TIMING)
endif()
option(GANGSTAR_VERTEX_SOURCES "Diagnostic, with zoom 4: which copied vertices change between frames" OFF)
if (GANGSTAR_VERTEX_SOURCES)
  add_definitions(-DGANGSTAR_VERTEX_SOURCES)
endif()
set(GANGSTAR_FUNC_TIMING_ZOOM "" CACHE STRING "Time one step closely instead: 1 or 2 object collection, 3 physics, 4 drawing, 5 stalls, 6 parts of a drawn frame")
if (GANGSTAR_FUNC_TIMING_ZOOM)
  add_definitions(-DGANGSTAR_FUNC_TIMING_ZOOM=${GANGSTAR_FUNC_TIMING_ZOOM})
endif()
option(GANGSTAR_SKIN_SPLIT "Run the engine's software skinning loops split across cores, with identical output" OFF)
option(GANGSTAR_NEON_SKIN_VERIFY "Diagnostic: let the engine skin, and compare the split result with it" OFF)
if (GANGSTAR_NEON_SKIN_VERIFY AND NOT GANGSTAR_SKIN_SPLIT)
  message(FATAL_ERROR "GANGSTAR_NEON_SKIN_VERIFY needs GANGSTAR_SKIN_SPLIT")
endif()
if (GANGSTAR_SKIN_SPLIT)
  add_definitions(-DGANGSTAR_NEON_SKIN -DGANGSTAR_SKIN_SPLIT)
endif()
if (GANGSTAR_NEON_SKIN_VERIFY)
  add_definitions(-DGANGSTAR_NEON_SKIN_VERIFY)
endif()
option(GANGSTAR_POSE_SPLIT "Blend and write character poses split across cores, with the engine's own math" OFF)
option(GANGSTAR_POSE_SPLIT_VERIFY "Diagnostic: also run the engine's loop and compare the split result with it" OFF)
if (GANGSTAR_POSE_SPLIT_VERIFY AND NOT GANGSTAR_POSE_SPLIT)
  message(FATAL_ERROR "GANGSTAR_POSE_SPLIT_VERIFY needs GANGSTAR_POSE_SPLIT")
endif()
if (GANGSTAR_POSE_SPLIT)
  add_definitions(-DGANGSTAR_POSE_SPLIT)
endif()
if (GANGSTAR_POSE_SPLIT_VERIFY)
  add_definitions(-DGANGSTAR_POSE_SPLIT_VERIFY)
endif()
option(GANGSTAR_OBJECT_COLLECT "Collect the objects to draw with cheaper walks and lookups, in the same order" OFF)
option(GANGSTAR_OBJECT_COLLECT_VERIFY "Diagnostic: let the engine collect the objects, and compare with it" OFF)
if (GANGSTAR_OBJECT_COLLECT_VERIFY AND NOT GANGSTAR_OBJECT_COLLECT)
  message(FATAL_ERROR "GANGSTAR_OBJECT_COLLECT_VERIFY needs GANGSTAR_OBJECT_COLLECT")
endif()
if (GANGSTAR_OBJECT_COLLECT)
  add_definitions(-DGANGSTAR_OBJECT_COLLECT)
endif()
if (GANGSTAR_OBJECT_COLLECT_VERIFY)
  add_definitions(-DGANGSTAR_OBJECT_COLLECT_VERIFY)
endif()
option(GANGSTAR_STATIC_BUFFERS "Draw settled engine vertex buffers in place instead of copying them" OFF)
option(GANGSTAR_STATIC_BUFFERS_VERIFY "Diagnostic: copy as before, and check that settled buffers do not change" OFF)
if (GANGSTAR_STATIC_BUFFERS_VERIFY AND NOT GANGSTAR_STATIC_BUFFERS)
  message(FATAL_ERROR "GANGSTAR_STATIC_BUFFERS_VERIFY needs GANGSTAR_STATIC_BUFFERS")
endif()
if (GANGSTAR_STATIC_BUFFERS)
  if (NOT GANGSTAR_SELECTIVE_VERTEX_COPY)
    message(FATAL_ERROR "GANGSTAR_STATIC_BUFFERS needs GANGSTAR_SELECTIVE_VERTEX_COPY")
  endif()
  add_definitions(-DGANGSTAR_STATIC_BUFFERS)
endif()
option(GANGSTAR_STATIC_BUFFERS_COMPARE "Diagnostic: alternate with copying everything and log both frame times" OFF)
if (GANGSTAR_STATIC_BUFFERS_COMPARE)
  if (GANGSTAR_STATIC_BUFFERS_VERIFY OR NOT GANGSTAR_STATIC_BUFFERS)
    message(FATAL_ERROR "GANGSTAR_STATIC_BUFFERS_COMPARE needs GANGSTAR_STATIC_BUFFERS, without VERIFY")
  endif()
  add_definitions(-DGANGSTAR_STATIC_BUFFERS_COMPARE)
endif()
if (GANGSTAR_STATIC_BUFFERS_VERIFY)
  add_definitions(-DGANGSTAR_STATIC_BUFFERS_VERIFY)
endif()
option(GANGSTAR_HIDDEN_CHECK "Diagnostic: count how many animated pieces and other draws reach the screen" OFF)
if (GANGSTAR_HIDDEN_CHECK)
  add_definitions(-DGANGSTAR_HIDDEN_CHECK)
endif()
option(GANGSTAR_OCCLUSION "Do not draw separate objects that the city covers" OFF)
option(GANGSTAR_OCCLUSION_VERIFY "Diagnostic: draw them anyway, and count those that did reach the screen" OFF)
option(GANGSTAR_OCCLUSION_COMPARE "Diagnostic: alternate with drawing everything and log both frame times" OFF)
if (GANGSTAR_OCCLUSION)
  if (NOT GANGSTAR_OBJECT_COLLECT OR GANGSTAR_OBJECT_COLLECT_VERIFY)
    message(FATAL_ERROR "GANGSTAR_OCCLUSION needs GANGSTAR_OBJECT_COLLECT, without its VERIFY")
  endif()
  add_definitions(-DGANGSTAR_OCCLUSION)
endif()
if (GANGSTAR_OCCLUSION_VERIFY)
  if (NOT GANGSTAR_OCCLUSION OR NOT GANGSTAR_HIDDEN_CHECK OR GANGSTAR_OCCLUSION_COMPARE)
    message(FATAL_ERROR "GANGSTAR_OCCLUSION_VERIFY needs GANGSTAR_OCCLUSION and GANGSTAR_HIDDEN_CHECK, without COMPARE")
  endif()
  add_definitions(-DGANGSTAR_OCCLUSION_VERIFY)
endif()
if (GANGSTAR_OCCLUSION_COMPARE)
  if (NOT GANGSTAR_OCCLUSION)
    message(FATAL_ERROR "GANGSTAR_OCCLUSION_COMPARE needs GANGSTAR_OCCLUSION")
  endif()
  add_definitions(-DGANGSTAR_OCCLUSION_COMPARE)
endif()
option(GANGSTAR_ANIM_WALK "Animate and place the scene objects with a cheaper walk, in the same order" OFF)
if (GANGSTAR_ANIM_WALK)
  add_definitions(-DGANGSTAR_ANIM_WALK)
endif()
option(GANGSTAR_AB "Diagnostic: switch the material copy off and on every second and log both frame times" OFF)
if (GANGSTAR_AB)
  add_definitions(-DGANGSTAR_AB)
endif()
option(GANGSTAR_SKIP_FLUSH "Leave out the engine's flush before each swap: it costs the GPU an empty full-screen pass" OFF)
if (GANGSTAR_SKIP_FLUSH)
  add_definitions(-DGANGSTAR_SKIP_FLUSH)
endif()
option(GANGSTAR_GPU_TIME "Diagnostic: measure how long the graphics chip needs per frame" OFF)
if (GANGSTAR_GPU_TIME)
  add_definitions(-DGANGSTAR_GPU_TIME)
endif()
option(GANGSTAR_KEPT_LISTS "Keep unchanged city triangle lists in GPU memory instead of copying them for every draw" OFF)
if (GANGSTAR_KEPT_LISTS)
  if (NOT GANGSTAR_VITAGL_INDEX_COPY_MAX)
    message(FATAL_ERROR "GANGSTAR_KEPT_LISTS needs GANGSTAR_VITAGL_INDEX_COPY_MAX")
  endif()
  add_definitions(-DGANGSTAR_KEPT_LISTS)
endif()
option(GANGSTAR_KEPT_LISTS_VERIFY "Diagnostic: compare every kept list with the engine's before drawing it" OFF)
if (GANGSTAR_KEPT_LISTS_VERIFY)
  add_definitions(-DGANGSTAR_KEPT_LISTS_VERIFY)
endif()
option(GANGSTAR_MATERIAL_COPY "Write the driver's material copy over the old one instead of allocating it again" OFF)
if (GANGSTAR_MATERIAL_COPY)
  add_definitions(-DGANGSTAR_MATERIAL_COPY)
endif()
option(GANGSTAR_TEXT_CACHE "Keep the finished letters of a text until it changes, as the engine can" OFF)
if (GANGSTAR_TEXT_CACHE)
  add_definitions(-DGANGSTAR_TEXT_CACHE)
endif()
option(GANGSTAR_SKY_VIEW "Do not draw pieces of the sky that are outside the view" OFF)
option(GANGSTAR_SKY_VIEW_VERIFY "Diagnostic: draw them anyway, and count their pixels" OFF)
if (GANGSTAR_SKY_VIEW)
  add_definitions(-DGANGSTAR_SKY_VIEW)
endif()
if (GANGSTAR_SKY_VIEW_VERIFY)
  if (NOT GANGSTAR_SKY_VIEW OR NOT GANGSTAR_HIDDEN_CHECK OR GANGSTAR_OCCLUSION_VERIFY)
    message(FATAL_ERROR "GANGSTAR_SKY_VIEW_VERIFY needs GANGSTAR_SKY_VIEW and GANGSTAR_HIDDEN_CHECK, without GANGSTAR_OCCLUSION_VERIFY")
  endif()
  add_definitions(-DGANGSTAR_SKY_VIEW_VERIFY)
endif()
set_source_files_properties(source/gangstar_sky_view.c PROPERTIES COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off")
# The C library leaves its list of open files unlocked: see source/gangstar_stdio_lock.c.
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "-Wl,--wrap=__sfp,--wrap=__sfp_lock_acquire,--wrap=__sfp_lock_release")
option(GANGSTAR_HEAP_CHECK "Diagnostic: catch writes into freed memory, checked once a frame" OFF)
if (GANGSTAR_HEAP_CHECK)
  add_definitions(-DGANGSTAR_HEAP_CHECK)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE source/gangstar_heap_check.c)
  target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "-Wl,--wrap=free,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=__malloc_lock,--wrap=__malloc_unlock")
endif()
option(GANGSTAR_TEST_SPOT "Test only: Continue starts at the exact saved position instead of a respawn point" OFF)
if (GANGSTAR_TEST_SPOT)
  if (NOT GANGSTAR_RELEASE_PERF_LOG)
    message(FATAL_ERROR "GANGSTAR_TEST_SPOT needs GANGSTAR_RELEASE_PERF_LOG")
  endif()
  add_definitions(-DGANGSTAR_TEST_SPOT)
endif()
option(GANGSTAR_PHYSICS_WALK "Walk the physics lists with early memory fetches, with the same decisions" OFF)
option(GANGSTAR_PHYSICS_WALK_VERIFY "Diagnostic: let the engine walk the physics lists, and compare with it" OFF)
if (GANGSTAR_PHYSICS_WALK_VERIFY AND NOT GANGSTAR_PHYSICS_WALK)
  message(FATAL_ERROR "GANGSTAR_PHYSICS_WALK_VERIFY needs GANGSTAR_PHYSICS_WALK")
endif()
if (GANGSTAR_PHYSICS_WALK)
  add_definitions(-DGANGSTAR_PHYSICS_WALK)
endif()
option(GANGSTAR_PHYSICS_WALK_COMPARE "Diagnostic: alternate with the engine's walks and log the time of both" OFF)
if (GANGSTAR_PHYSICS_WALK_COMPARE)
  if (GANGSTAR_PHYSICS_WALK_VERIFY OR NOT GANGSTAR_PHYSICS_WALK)
    message(FATAL_ERROR "GANGSTAR_PHYSICS_WALK_COMPARE needs GANGSTAR_PHYSICS_WALK, without VERIFY")
  endif()
  add_definitions(-DGANGSTAR_PHYSICS_WALK_COMPARE)
endif()
if (GANGSTAR_PHYSICS_WALK_VERIFY)
  add_definitions(-DGANGSTAR_PHYSICS_WALK_VERIFY)
endif()
set_source_files_properties(source/gangstar_physics_walk.c PROPERTIES COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off")
set_source_files_properties(source/gangstar_occlusion.c PROPERTIES COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off")
set_source_files_properties(source/gangstar_skin_neon.c PROPERTIES COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off")
option(GANGSTAR_VITAGL_VERTEX_COPY_AHEAD "Fetch vertices ahead while vitaGL copies them" OFF)
option(GANGSTAR_VITAGL_VERTEX_COPY_AHEAD_COMPARE "Diagnostic, with GANGSTAR_AB: count and time that copy and the system's in turn" OFF)
if (GANGSTAR_VITAGL_VERTEX_COPY_AHEAD)
  string(APPEND VITAGL_MAKE_FLAGS " RIO_VERTEX_COPY_AHEAD=1")
  if (GANGSTAR_VITAGL_VERTEX_COPY_AHEAD_COMPARE)
    string(APPEND VITAGL_MAKE_FLAGS " RIO_VERTEX_COPY_AHEAD_COMPARE=1")
    add_definitions(-DGANGSTAR_VITAGL_VERTEX_COPY_AHEAD_COMPARE)
  endif()
endif()
option(GANGSTAR_VITAGL_INDEX_COPY_MAX "Copy client 16-bit indices and find their maximum in one pass" OFF)
if (GANGSTAR_VITAGL_INDEX_COPY_MAX)
  string(APPEND VITAGL_MAKE_FLAGS " RIO_INDEX_COPY_MAX=1")
  add_definitions(-DGANGSTAR_VITAGL_INDEX_COPY_MAX)
endif()
string(APPEND VITAGL_MAKE_FLAGS " SAFE_DRAW=1")
if (GANGSTAR_PEDESTRIAN_NEAR_MIPS)
  string(APPEND VITAGL_MAKE_FLAGS " RIO_NEAR_MIPS=1")
endif()
# This revision's GC worker advances the producer's global queue/index. Running
# it concurrently with draw uploads can overwrite retirement entries. Collect
# on the render thread, preserving the existing four-frame retirement delay.
string(APPEND VITAGL_MAKE_FLAGS " SINGLE_THREADED_GC=1")
string(APPEND VITAGL_MAKE_FLAGS " HAVE_SHADER_CACHE=1")
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
  "GANGSTAR_VITAGL_BUILD_FLAGS=\"${VITAGL_MAKE_FLAGS}\"")


separate_arguments(VITAGL_MAKE_ARGS UNIX_COMMAND "${VITAGL_MAKE_FLAGS}")

set(VITAGL_DIR ${CMAKE_SOURCE_DIR}/lib/vitagl)
set(VITAGL_LIB ${VITAGL_DIR}/libvitaGL.a)

# Force a full rebuild of vitaGL whenever VITAGL_MAKE_FLAGS change
set(VITAGL_FLAGS_STAMP ${CMAKE_BINARY_DIR}/vitagl_flags.stamp)
set(vitagl_old_flags "")
if (EXISTS ${VITAGL_FLAGS_STAMP})
  file(READ ${VITAGL_FLAGS_STAMP} vitagl_old_flags)
endif()
if (NOT vitagl_old_flags STREQUAL VITAGL_MAKE_FLAGS)
  file(GLOB_RECURSE vitagl_stale_objs ${VITAGL_DIR}/source/*.o)
  file(REMOVE ${vitagl_stale_objs} ${VITAGL_LIB})
  file(WRITE ${VITAGL_FLAGS_STAMP} "${VITAGL_MAKE_FLAGS}")
endif()

include(ProcessorCount)
ProcessorCount(VITAGL_NPROC)
if (VITAGL_NPROC EQUAL 0)
  set(VITAGL_NPROC 4)
endif()

add_custom_target(vitaGL_build
                  # Nested sources include <vitaGL.h>; use the bundled header
                  # even when vitaGL has not previously been installed in SDK.
                  COMMAND make -C ${VITAGL_DIR} -j${VITAGL_NPROC}
                          "CPPFLAGS=-I${VITAGL_DIR}/source" ${VITAGL_MAKE_ARGS}
                  BYPRODUCTS ${VITAGL_LIB}
                  COMMENT "Building VitaGL"
                  VERBATIM)

add_library(vitaGL STATIC IMPORTED)
set_target_properties(vitaGL PROPERTIES
                      IMPORTED_LOCATION ${VITAGL_LIB}
                      INTERFACE_INCLUDE_DIRECTORIES ${VITAGL_DIR}/source)
add_dependencies(${CMAKE_PROJECT_NAME} vitaGL_build)

target_include_directories(${CMAKE_PROJECT_NAME} SYSTEM
                           PUBLIC ${CMAKE_SOURCE_DIR}/lib
                           )

target_include_directories(${CMAKE_PROJECT_NAME}
                           PUBLIC ${CMAKE_SOURCE_DIR}/source
                           )


target_link_libraries(${CMAKE_PROJECT_NAME}
                      -Wl,--whole-archive pthread -Wl,--no-whole-archive
                      OpenSLES
                      sndfile
                      mp3lame
                      mpg123
                      opus
                      vorbis
                      ogg
                      vorbisenc
                      vorbisfile
                      FLAC
                      stdc++
                      vitaGL
                      vitashark
                      SceShaccCgExt
                      taihen_stub
                      SceShaccCg_stub
                      z
                      m
                      ScePgf_stub
                      mathneon
                      kubridge_stub
                      ${CMAKE_BINARY_DIR}/lib/libc_bridge/stubs/libSceLibcBridge_stub.a
                      SceHid_stub
                      SceTouch_stub
                      SceMotion_stub
                      SceAppMgr_stub
                      SceAppUtil_stub
                      SceAudio_stub
                      SceAudioIn_stub
                      SceCommonDialog_stub
                      SceDisplay_stub
                      SceKernelDmacMgr_stub
                      SceFios2_stub
                      SceCtrl_stub
                      SceGxm_stub
                      ScePower_stub
                      SceTouch_stub
                      SceVshBridge_stub
                      )

vita_create_self(eboot.bin ${CMAKE_PROJECT_NAME} UNSAFE NOASLR)
vita_create_vpk(${VITA_VPKNAME}.vpk ${VITA_TITLEID} eboot.bin
                VERSION ${VITA_VERSION}
                NAME ${VITA_APP_NAME}
                FILE ${CMAKE_SOURCE_DIR}/extras/cpuinfo cpuinfo
                ${CMAKE_SOURCE_DIR}/extras/meminfo meminfo
                ${CMAKE_SOURCE_DIR}/extras/urandom urandom
                ${CMAKE_SOURCE_DIR}/extras/livearea/icon0.png sce_sys/icon0.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/pic0.png sce_sys/pic0.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/startup.png sce_sys/livearea/contents/startup.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/bg0.png sce_sys/livearea/contents/bg0.png
                ${CMAKE_SOURCE_DIR}/extras/livearea/template.xml sce_sys/livearea/contents/template.xml
                )

# Hardware deployment is explicit through tools/vita_test.py; see docs/INSTALLING.md.
