#!/usr/bin/env bash
set -euo pipefail
GANGSTAR_TEST_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$GANGSTAR_TEST_ROOT"
python3 tools/test_build_profile.py
python3 tools/test_spawn_fps.py
python3 tools/test_vita_ped_mip_ab.py
mkdir -p work/tests
cc -std=c11 -O2 -Wall -Wextra -Werror tools/test_gangstar_near_mips.c -o work/tests/near_mips
work/tests/near_mips
mkdir -p work/tests
cc -std=gnu11 -O2 -frounding-math -Wall -Wextra -Werror -pthread tools/test_gangstar_udiv_vfp.c -o work/tests/gangstar_udiv_vfp -lm
work/tests/gangstar_udiv_vfp
cc -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror tools/test_gangstar_scene_transform.c -o work/tests/gangstar_scene_transform
work/tests/gangstar_scene_transform
for pedestrian_edge in 0 256 512 1024; do
  cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-unused-result -DGANGSTAR_SMALL_LIGHTMAPS -DGANGSTAR_PEDESTRIAN_TEXTURE_EDGE=$pedestrian_edge -Wl,--wrap=open -Wl,--wrap=fstat -I source -pthread tools/test_gangstar_pedestrian_texture.c -o work/tests/pedestrian_texture
  work/tests/pedestrian_texture
done
cc -std=c11 -O2 -Wall -Wextra -Werror -Isource tools/test_gangstar_texture_fault.c -o work/tests/texture_fault
work/tests/texture_fault
python3 tools/test_gangstar_save_identity.py
python3 tools/test_gangstar_storage_trace.py
python3 tools/test_gangstar_memory_log.py
python3 tools/test_gangstar_stream_prefetch.py
python3 tools/test_gangstar_stream_residency.py
python3 tools/test_gangstar_texture_refs.py
cc -std=c11 -O2 -Wall -Wextra -Werror -Isource tools/test_gangstar_material_dispatch.c -o work/tests/material_dispatch
python3 tools/test_gangstar_material_dispatch.py
python3 tools/test_gangstar_task_read.py
work/tests/material_dispatch
mkdir -p work/tests
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_buttons.c -o work/tests/gangstar_buttons
work/tests/gangstar_buttons
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_audio_chunk.c -o work/tests/gangstar_audio_chunk
work/tests/gangstar_audio_chunk
cc -std=c11 -O3 -Wall -Wextra -Werror -I source source/gangstar_adpcm.c tools/test_gangstar_adpcm.c -o work/tests/gangstar_adpcm
cc -std=c11 -O3 -Wall -Wextra -Werror -I source source/gangstar_adpcm.c source/gangstar_adpcm_stream.c tools/test_gangstar_adpcm_stream.c -o work/tests/gangstar_adpcm_stream
work/tests/gangstar_adpcm_stream
work/tests/gangstar_adpcm
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_audio_sched.c -o work/tests/gangstar_audio_sched
work/tests/gangstar_audio_sched
cc -std=c11 -O2 -Wall -Wextra -Werror -I source -pthread source/gangstar_audio_probe.c tools/test_gangstar_audio_probe.c -o work/tests/gangstar_audio_probe
work/tests/gangstar_audio_probe
cc -std=c11 -O2 -Wall -Wextra -Werror -I source -pthread source/gangstar_file_names.c tools/test_gangstar_file_names.c -o work/tests/gangstar_file_names
work/tests/gangstar_file_names
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -I source source/gangstar_loose_index.c tools/test_gangstar_loose_index.c -o work/tests/gangstar_loose_index
work/tests/gangstar_loose_index
# Release builds drop these log macros with their arguments: set-up calls must not hide there.
! grep -nE 'l_(info|debug|success|wait)\(.*_(init|install)[a-z_]*\(' source/*.c source/reimpl/*.c source/utils/*.c
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_obb_path.c -o work/tests/gangstar_obb_path
work/tests/gangstar_obb_path
cc -std=c11 -O2 -Wall -Wextra -Werror -I source -pthread source/gangstar_mutex.c tools/test_gangstar_mutex.c -o work/tests/gangstar_mutex
# Native profiler: actual thunk/relocation code on ARM under user-mode emulation (optional tools).
if command -v arm-linux-gnueabihf-gcc >/dev/null && command -v qemu-arm >/dev/null; then
  for mode in -marm -mthumb; do
    arm-linux-gnueabihf-gcc -std=gnu11 -O2 $mode -static -Wall -Wextra -Werror -DGANGSTAR_NATIVE_PROFILER -DDEBUG_SOLOADER '-DRIO_PROF_SITES_HEADER="test_sites.h"' -I tools/native_profile_test/mock -I tools/native_profile_test -I source tools/native_profile_test/test.c tools/native_profile_test/functions.S source/gangstar_native_profile.c -o work/tests/native_profile$mode -lpthread
    qemu-arm work/tests/native_profile$mode
  done
else
  echo "Native profiler emulation test skipped (needs arm-linux-gnueabihf-gcc and qemu-arm)"
fi
work/tests/gangstar_mutex
cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source/utils tools/test_gangstar_alpha_overwrite.c -o work/tests/gangstar_alpha_overwrite
work/tests/gangstar_alpha_overwrite
cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source/utils tools/test_gangstar_etc_reserve.c -o work/tests/gangstar_etc_reserve
work/tests/gangstar_etc_reserve
python3 tools/test_gangstar_etc_initial.py
python3 tools/test_gangstar_review_popup.py
python3 tools/test_gangstar_etc_fallback.py
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I source -I lib/vitagl/source/utils -I tools/test_mocks tools/test_gangstar_memory_relief.c -o work/tests/gangstar_memory_relief
work/tests/gangstar_memory_relief
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -pthread -Wall -Wextra -Werror -I source -I tools/test_mocks tools/test_gangstar_lightmap_pool.c -o work/tests/gangstar_lightmap_pool
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I source -I tools/test_mocks tools/test_gangstar_spawn_gc.c -o work/tests/gangstar_spawn_gc
cc -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror -I source -I tools/test_mocks tools/test_gangstar_matrix.c -o work/tests/gangstar_matrix -lm
work/tests/gangstar_matrix
work/tests/gangstar_spawn_gc
work/tests/gangstar_lightmap_pool
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -pthread -Wall -Wextra -Werror -I source -I tools/test_mocks tools/test_gangstar_spill_pool.c -o work/tests/gangstar_spill_pool
work/tests/gangstar_spill_pool
python3 tools/test_gangstar_spill_hooks.py
python3 tools/test_gangstar_gc_census.py
python3 tools/test_gangstar_gc_extent.py
python3 tools/test_gangstar_texture_alloc_census.py
python3 tools/test_gangstar_texture_upload_context.py
python3 tools/test_gangstar_pedestrian_mips.py
python3 tools/test_gangstar_car_stream.py
python3 tools/test_gangstar_car_reader.py
for car_flags in '' '-DGANGSTAR_CAR_TEXTURE_LOD'; do
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -DGANGSTAR_SMALL_LIGHTMAPS -DGANGSTAR_WORLD_TEXTURE_LOD -DGANGSTAR_TEXTURE_LOD_EDGE=512 $car_flags -Wl,--wrap=open -Wl,--wrap=fstat -Wall -Wextra -Werror -I source -pthread tools/test_gangstar_car_texture_lod.c -o work/tests/car_texture_lod
work/tests/car_texture_lod
done
cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source/utils tools/test_gangstar_retire_queue.c -o work/tests/gangstar_retire_queue
work/tests/gangstar_retire_queue
cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source/utils tools/test_gangstar_compressed_mips.c -o work/tests/gangstar_compressed_mips
work/tests/gangstar_compressed_mips
cc -std=c11 -O2 -D_POSIX_C_SOURCE=200809L -DDEBUG_SOLOADER -DGANGSTAR_ASYNC_LOG '-DDATA_PATH="test/"' -Wall -Wextra -Werror -I tools/logger_mocks -I source -pthread source/utils/logger.c tools/test_gangstar_logger.c -o work/tests/gangstar_logger
work/tests/gangstar_logger
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_path_index.c -o work/tests/gangstar_path_index
work/tests/gangstar_path_index
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_texture_pin.c -o work/tests/gangstar_texture_pin
work/tests/gangstar_texture_pin
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_texture_identity.c -o work/tests/gangstar_texture_identity
work/tests/gangstar_texture_identity
for edge in 1024 512; do
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -DGANGSTAR_SMALL_LIGHTMAPS -DGANGSTAR_TEXTURE_LOD_EDGE=$edge -Wl,--wrap=open -Wl,--wrap=fstat -Wall -Wextra -Werror -I source    -pthread source/gangstar_texture_lod.c tools/test_gangstar_texture_lod.c -o work/tests/gangstar_texture_lod
work/tests/gangstar_texture_lod
done
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -DGANGSTAR_SMALL_LIGHTMAPS -DGANGSTAR_WORLD_TEXTURE_LOD -DGANGSTAR_TEXTURE_LOD_EDGE=512 -Wl,--wrap=open -Wl,--wrap=fstat -Wall -Wextra -Werror -I source -pthread source/gangstar_texture_lod.c tools/test_gangstar_texture_lod.c -o work/tests/gangstar_world_texture_lod
work/tests/gangstar_world_texture_lod --original
work/tests/gangstar_world_texture_lod
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_pak_lookup.c -o work/tests/gangstar_pak_lookup
work/tests/gangstar_pak_lookup
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_pedals.c -o work/tests/gangstar_pedals
work/tests/gangstar_pedals
cc -std=c11 -O2 -Wall -Wextra -Werror -I source    tools/test_gangstar_route_cache.c -o work/tests/gangstar_route_cache
work/tests/gangstar_route_cache
cc -std=c11 -O2 -Wall -Wextra -Werror -I source    tools/test_gangstar_startup_trampoline.c -o work/tests/gangstar_startup_trampoline
work/tests/gangstar_startup_trampoline
cc -std=c11 -O2 -DDEBUG_SOLOADER -Wall -Wextra -Werror -I tools/test_mocks -I source    source/gangstar_wait_perf.c tools/test_gangstar_wait_perf.c -o work/tests/gangstar_wait_perf
work/tests/gangstar_wait_perf
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -I source -pthread    source/gangstar_trophies.c tools/test_gangstar_trophies.c -o work/tests/gangstar_trophies
work/tests/gangstar_trophies
cc -std=c11 -O2 -DDEBUG_SOLOADER -DGANGSTAR_UPLOAD_STAGES -Wall -Wextra -Werror -I tools/test_mocks -I source    source/gangstar_asset_perf.c tools/test_gangstar_asset_perf.c -lz -o work/tests/gangstar_asset_perf
work/tests/gangstar_asset_perf
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -I tools/test_mocks -I source    source/gangstar_shader_warmup.c tools/test_gangstar_shader_warmup.c -o work/tests/gangstar_shader_warmup
work/tests/gangstar_shader_warmup
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -I source -pthread    source/gangstar_archive_cache.c tools/test_gangstar_archive_cache.c -o work/tests/gangstar_archive_cache
work/tests/gangstar_archive_cache
cc -std=c11 -O2 -D_GNU_SOURCE -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread    source/gangstar_archive_cache.c source/gangstar_archive_io.c tools/test_gangstar_archive_io.c -Wl,--wrap=lseek -o work/tests/gangstar_archive_io
for block_kib in 32 64; do
  cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -DRIO_CACHE_BLOCK_KIB="$block_kib" -Wall -Wextra -Werror -I source -pthread      source/gangstar_archive_cache.c tools/test_gangstar_archive_cache.c -o work/tests/gangstar_archive_cache_small
  work/tests/gangstar_archive_cache_small
  cc -std=c11 -O2 -D_GNU_SOURCE -D_XOPEN_SOURCE=700 -DRIO_CACHE_BLOCK_KIB="$block_kib" -DGANGSTAR_ARCHIVE_POSITION_CACHE -DGANGSTAR_ARCHIVE_READ_POSITION_CACHE -DGANGSTAR_ARCHIVE_VIRTUAL_CURSOR -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread      source/gangstar_archive_cache.c source/gangstar_archive_io.c tools/test_gangstar_archive_io.c -Wl,--wrap=lseek -o work/tests/gangstar_archive_io_small
  work/tests/gangstar_archive_io_small
done
work/tests/gangstar_archive_io
cc -std=c11 -Wall -Wextra -Werror -I tools/test_mocks -I source    source/gangstar_audio_output.c tools/test_gangstar_audio_output.c -o work/tests/gangstar_audio_output
work/tests/gangstar_audio_output
cc -std=c11 -Wall -Wextra -Werror -I source    tools/test_gangstar_analog.c -lm -o work/tests/gangstar_analog
work/tests/gangstar_analog
cc -std=c11 -Wall -Wextra -Werror -I source    tools/test_memory_policy.c -o work/tests/memory_policy
work/tests/memory_policy
cc -std=c11 -Wall -Wextra -Werror -I source    source/gangstar_platform_data.c tools/test_platform_data.c -o work/tests/platform_data
work/tests/platform_data
cc -std=c11 -Wall -Wextra -Werror -I source    source/gangstar_library_policy.c tools/test_library_policy.c -o work/tests/library_policy
work/tests/library_policy
cc -std=c11 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I source    tools/test_android_stat.c -o work/tests/android_stat
work/tests/android_stat
cc -std=c11 -O2 -Wall -Wextra -Werror -I source    tools/test_object_set.c -o work/tests/object_set
work/tests/object_set
cc -std=c11 -Wall -Wextra -Werror -I source    tools/test_perf_policy.c -o work/tests/perf_policy
work/tests/perf_policy

# Exercise the independent virtual-cursor flag with tell/read shortcuts off.
cc -std=c11 -O2 -D_GNU_SOURCE -D_XOPEN_SOURCE=700 -DGANGSTAR_ARCHIVE_VIRTUAL_CURSOR -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_archive_cache.c source/gangstar_archive_io.c tools/test_gangstar_archive_io.c -Wl,--wrap=lseek -o work/tests/gangstar_archive_virtual_cursor
work/tests/gangstar_archive_virtual_cursor

# Larger compiled cache plus smaller runtime capacity fallback.
cc -std=c11 -O2 -D_XOPEN_SOURCE=700 -DRIO_CACHE_MIB=64 -DRIO_CACHE_BLOCK_KIB=32 -Wall -Wextra -Werror -I source -pthread source/gangstar_archive_cache.c tools/test_gangstar_archive_cache.c -o work/tests/gangstar_archive_cache_64m
work/tests/gangstar_archive_cache_64m
cc -std=c11 -O2 -D_GNU_SOURCE -D_XOPEN_SOURCE=700 -DRIO_CACHE_MIB=64 -DRIO_CACHE_BLOCK_KIB=32 -DGANGSTAR_ARCHIVE_POSITION_CACHE -DGANGSTAR_ARCHIVE_READ_POSITION_CACHE -DGANGSTAR_ARCHIVE_VIRTUAL_CURSOR -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_archive_cache.c source/gangstar_archive_io.c tools/test_gangstar_archive_io.c -Wl,--wrap=lseek -o work/tests/gangstar_archive_io_64m
work/tests/gangstar_archive_io_64m

cc -std=c11 -O2 -D_GNU_SOURCE -D_XOPEN_SOURCE=700 -DRIO_CACHE_MIB=64 -DRIO_CACHE_BLOCK_KIB=32 -DRIO_TEST_FAIL_LARGE -DGANGSTAR_ARCHIVE_VIRTUAL_CURSOR -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_archive_cache.c source/gangstar_archive_io.c tools/test_gangstar_archive_io.c -Wl,--wrap=lseek -o work/tests/gangstar_archive_io_fallback
work/tests/gangstar_archive_io_fallback

cc -std=c11 -O2 -Wall -Wextra -Werror -I tools/test_mocks source/gangstar_heap_wrap.c tools/test_gangstar_heap_wrap.c -o work/tests/gangstar_heap_wrap
work/tests/gangstar_heap_wrap

python3 tools/test_heap_ledger.py

cc -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_jni_classes.c -o work/tests/gangstar_jni_classes
work/tests/gangstar_jni_classes

cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_stream_guard.c -o work/tests/gangstar_stream_guard
work/tests/gangstar_stream_guard

cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_archive_cache.c source/gangstar_archive_io.c tools/test_gangstar_shared_archive.c -Wl,--wrap=open -Wl,--wrap=stat -Wl,--wrap=fstat -Wl,--wrap=pread -o work/tests/gangstar_shared_archive
cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_atlas_stream.c tools/test_gangstar_atlas_stream.c -o work/tests/gangstar_atlas_stream
work/tests/gangstar_atlas_stream
cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_atlas_stream.c tools/test_gangstar_atlas_tiny.c -o work/tests/gangstar_atlas_tiny
work/tests/gangstar_atlas_tiny
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_script_pace.c -o work/tests/gangstar_script_pace
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_static_query.c -o work/tests/gangstar_static_query
work/tests/gangstar_static_query
cc -std=gnu11 -O2 -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_memcpy.c -o work/tests/gangstar_memcpy
work/tests/gangstar_memcpy
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_find_random.c -o work/tests/gangstar_find_random
work/tests/gangstar_find_random
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_name_index.c -o work/tests/gangstar_name_index
work/tests/gangstar_name_index
cc -std=c11 -O1 -g -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source source/gangstar_save_writer.c tools/test_gangstar_save_writer.c -pthread -o work/tests/gangstar_save_writer
work/tests/gangstar_save_writer
cc -std=c11 -O1 -g -D_GNU_SOURCE -fsanitize=thread -Wall -Wextra -Werror -I source source/gangstar_save_writer.c tools/test_gangstar_save_writer.c -pthread -o work/tests/gangstar_save_writer_threads
work/tests/gangstar_save_writer_threads
cc -std=c11 -O1 -g -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_model_preread.c -o work/tests/gangstar_model_preread
work/tests/gangstar_model_preread
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_material_reuse.c -o work/tests/gangstar_material_reuse
work/tests/gangstar_material_reuse
work/tests/gangstar_script_pace
cc -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_atlas_stream.c tools/test_gangstar_atlas_stream.c -o work/tests/gangstar_atlas_stream_asan
cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source tools/test_vgl_ram_shader_cache.c -o work/tests/vgl_ram_shader_cache
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_height_memo.c -o work/tests/gangstar_height_memo
cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_stream_queue.c -o work/tests/gangstar_stream_queue
cc -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I source tools/test_gangstar_read_history.c -o work/tests/gangstar_read_history
work/tests/gangstar_stream_queue
work/tests/gangstar_read_history
work/tests/gangstar_height_memo
work/tests/vgl_ram_shader_cache
work/tests/gangstar_atlas_stream_asan
cc -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I tools/test_mocks -I source -pthread source/gangstar_atlas_stream.c tools/test_gangstar_atlas_tiny.c -o work/tests/gangstar_atlas_tiny_asan
work/tests/gangstar_atlas_tiny_asan
work/tests/gangstar_shared_archive

cc -std=c11 -O2 -Wall -Wextra -Werror -I source -I lib -pthread source/gangstar_jni_strings.c tools/test_gangstar_jni_strings.c -Wl,--wrap=calloc,--wrap=free -o work/tests/gangstar_jni_strings
work/tests/gangstar_jni_strings

cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_source_cache.c -Wl,--wrap=malloc,--wrap=free -o work/tests/gangstar_source_cache
work/tests/gangstar_source_cache
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I source -Wl,--wrap=open,--wrap=fstat,--wrap=close tools/test_gangstar_texture_hot.c source/gangstar_texture_hot.c -o work/tests/gangstar_texture_hot
work/tests/gangstar_texture_hot

python3 tools/test_gangstar_weapon_guard.py

python3 tools/test_gangstar_route_generation.py

cc -std=c11 -O2 -Wall -Wextra -Werror -pthread -DRIO_CACHE_BLOCK_KIB=32 -I source tools/test_gangstar_archive_batch.c source/gangstar_archive_cache.c -o work/tests/archive_batch
work/tests/archive_batch


cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_phase_timing.c -o work/tests/phase_timing
work/tests/phase_timing

cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_render_sample.c -o work/tests/render_sample
work/tests/render_sample

python3 tools/test_gangstar_render_hooks.py

cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source/utils tools/test_gangstar_vertex_range.c -o work/tests/vertex_range
work/tests/vertex_range
python3 tools/test_gangstar_vertex_range_draw.py
python3 tools/test_gangstar_vertex_range_streams.py
cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/vitagl/source/utils tools/test_gangstar_index_max.c -o work/tests/index_max
work/tests/index_max
python3 tools/test_gangstar_active_index_scan.py
python3 tools/test_gangstar_cull_thread_id.py
python3 tools/test_gangstar_profile_disabled.py
python3 tools/test_gangstar_clone_name.py
python3 tools/test_gangstar_selective_vertex.py
python3 tools/test_gangstar_vertex_scratch.py

python3 tools/test_gangstar_vertex_pool_alignment.py

cc -std=c11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_registration_profile.c -o work/tests/registration_profile
work/tests/registration_profile
python3 tools/test_gangstar_trace_idle.py
python3 tools/test_gangstar_trace_draw_timing.py

cc -std=c11 -O2 -Wall -Wextra -Werror -Isource tools/test_gangstar_vertex_watch.c -o work/tests/vertex_watch
work/tests/vertex_watch

python3 tools/test_gangstar_partial_lightmap.py

python3 tools/test_gangstar_touch_update.py

python3 tools/test_gangstar_recovery.py

python3 tools/test_gangstar_mission_intro.py

python3 tools/test_gangstar_fps_camera.py

python3 tools/test_gangstar_iap_offline.py

cc -std=c11 -O2 -Wall -Wextra -Werror -Isource tools/test_gangstar_vita_profile.c -o work/tests/vita_profile
work/tests/vita_profile
python3 tools/test_gangstar_device_model.py

python3 tools/test_gangstar_release.py

python3 tools/test_gangstar_release_routes.py
cc -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror -I source -I tools/test_mocks tools/test_gangstar_vertex_xform.c -o work/tests/gangstar_vertex_xform -lm
work/tests/gangstar_vertex_xform
cc -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror -I source -I tools/test_mocks tools/test_gangstar_morph_neon.c -o work/tests/gangstar_morph_neon -lm
work/tests/gangstar_morph_neon
python3 tools/test_gangstar_atomics.py
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -pthread -Wall -Wextra -Werror -Wno-unused-function -I source tools/test_gangstar_glq.c -o work/tests/gangstar_glq
work/tests/gangstar_glq
cc -std=gnu11 -O1 -g -fsanitize=thread -pthread -Wall -Wextra -Werror -Wno-unused-function -I source tools/test_gangstar_glq.c -o work/tests/gangstar_glq_tsan
work/tests/gangstar_glq_tsan
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_static_buffers.c -o work/tests/gangstar_static_buffers
work/tests/gangstar_static_buffers
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_sky_view.c -lm -o work/tests/gangstar_sky_view
work/tests/gangstar_sky_view
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_anim_walk.c -lm -o work/tests/gangstar_anim_walk
work/tests/gangstar_anim_walk
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I source tools/test_gangstar_material_copy.c -o work/tests/gangstar_material_copy
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I source tools/test_gangstar_kept_lists.c -o work/tests/gangstar_kept_lists
work/tests/gangstar_kept_lists
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror tools/test_vitagl_copy_ahead.c -o work/tests/vitagl_copy_ahead
work/tests/vitagl_copy_ahead
work/tests/gangstar_material_copy
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_occlusion.c -lm -o work/tests/gangstar_occlusion
work/tests/gangstar_occlusion
cc -std=gnu11 -O2 -pthread -Wall -Wextra -Werror -Wno-unused-function -DGLQ_RING_BYTES=65536u -I source tools/test_gangstar_glq.c -o work/tests/gangstar_glq_big
work/tests/gangstar_glq_big
# Without the small-draw copy the reused "UI" array must be caught as a mismatch.
cc -std=gnu11 -O1 -pthread -Wall -Wextra -Werror -Wno-unused-function -DGLQ_SMALL_DRAW_BYTES=0u -I source tools/test_gangstar_glq.c -o work/tests/gangstar_glq_neg
! work/tests/gangstar_glq_neg > /dev/null
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-unused-result -I source tools/test_gangstar_gpu_skin.c -o work/tests/gangstar_gpu_skin
work/tests/gangstar_gpu_skin
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-unused-result -DGANGSTAR_GPU_SKIN_LIT -I source tools/test_gangstar_gpu_skin.c -o work/tests/gangstar_gpu_skin_lit
cc -std=gnu11 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Wno-unused-result -I source tools/test_gangstar_gpu_skin_batch.c -o work/tests/gangstar_gpu_skin_batch
work/tests/gangstar_gpu_skin_batch
work/tests/gangstar_gpu_skin_lit
cc -std=gnu11 -O1 -g -fsanitize=thread -Wall -Wextra -Werror -DGANGSTAR_FORK_HOST_TEST -I source -pthread tools/test_gangstar_skin_split.c source/gangstar_fork.c source/gangstar_skin_neon.c -o work/tests/skin_split_tsan
work/tests/skin_split_tsan
cc -std=gnu11 -O2 -Wall -Wextra -Werror -DGANGSTAR_FORK_HOST_TEST -I source -pthread tools/test_gangstar_skin_split.c source/gangstar_fork.c source/gangstar_skin_neon.c -o work/tests/skin_split
work/tests/skin_split
cc -std=gnu11 -O1 -g -fsanitize=thread -Wall -Wextra -Werror -DGANGSTAR_FORK_HOST_TEST -I source -pthread tools/test_gangstar_pose_split.c source/gangstar_fork.c -o work/tests/pose_split
work/tests/pose_split
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I source tools/test_gangstar_fast_mod.c -o work/tests/fast_mod
work/tests/fast_mod
