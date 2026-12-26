cmake_minimum_required(VERSION 3.24)
project(EFMR LANGUAGES C CXX)
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Use a Windows x64 toolchain")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)

set(REVISION 0 CACHE STRING "Number of commits on main")
set(REV_COMMIT local CACHE STRING "Build revision")
set(FILE_TYPE VFT_DLL)
set(FILE_DESCRIPTION "Native Vulkan Mod runtime for Endfield")
set(FILE_NAME efmr.dll)
configure_file(src/bootstrap/version.rc.in version.rc @ONLY)
set(FILE_TYPE VFT_APP)
set(FILE_DESCRIPTION "EFMR loader")
set(FILE_NAME EFMRLoader.exe)
configure_file(src/bootstrap/version.rc.in loader_version.rc @ONLY)
add_subdirectory(vendor/minhook EXCLUDE_FROM_ALL)
set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_JIT OFF CACHE BOOL "" FORCE)
add_subdirectory(vendor/pcre2 EXCLUDE_FROM_ALL)
set(SPIRV-Headers_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/SPIRV-Headers")
set(SPIRV_SKIP_EXECUTABLES ON CACHE BOOL "" FORCE)
set(SPIRV_SKIP_TESTS ON CACHE BOOL "" FORCE)
set(SPIRV_WERROR OFF CACHE BOOL "" FORCE)
set(SKIP_SPIRV_TOOLS_INSTALL ON CACHE BOOL "" FORCE)
add_subdirectory(vendor/SPIRV-Tools EXCLUDE_FROM_ALL)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT ON CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
add_subdirectory(vendor/glslang EXCLUDE_FROM_ALL)
foreach(lib IN ITEMS SPIRV-Tools-static SPIRV-Tools-opt glslang)
  target_compile_options(${lib} PRIVATE /MP6)
endforeach()
add_library(reflect STATIC vendor/spirv-reflect/spirv_reflect.c)
target_include_directories(reflect PUBLIC vendor/spirv-reflect)

# The script interpreter and reference kernels also run without Vulkan.
add_library(efrules STATIC
  src/menu/controller.cpp src/menu/controller.h src/menu/layout.h src/menu/pointer_gate.h
  src/menu/palette.cpp src/menu/palette.h src/script/palette.h
  src/rig/skeleton.cpp src/rig/skeleton.h
  src/rig/weighted.cpp src/rig/weighted.h
  src/rig/pose_links.h
  src/rig/bind_correction.cpp src/rig/bind_correction.h
  src/rig/identity.cpp src/rig/identity.h
  src/uid/controller.cpp src/uid/controller.h
  src/uid/observation.h
  src/uid/settings.cpp src/uid/settings.h
  src/uid/visibility.cpp src/uid/visibility.h
  src/uid/legacy.cpp src/uid/legacy.h
  src/game/camera_math.h src/game/camera_pad.h
  src/game/camera_settings.cpp src/game/camera_settings.h
  src/game/squad_shortcut.cpp src/game/squad_shortcut.h src/game/squad_slots.h
  src/game/world_tick.h
  src/vulkan/frame/hdr_settings.cpp src/vulkan/frame/hdr_settings.h src/vulkan/frame/hdr_math.h

  src/efmi/core_kernels.cpp src/efmi/core_kernels.h
  src/efmi/head_field.cpp src/efmi/head_field.h
  src/efmi/brow_field.cpp src/efmi/brow_field.h
  src/efmi/shape_key.cpp src/efmi/shape_key.h
  src/efmi/quantized_shape.cpp src/efmi/quantized_shape.h
  src/efmi/image_file.cpp src/efmi/image_file.h src/efmi/binary_file.h
  src/efmi/resources.h
  src/efmi/rules.cpp src/efmi/rules.h
  src/efmi/shader_rule.h
  src/efmi/small_kernels.cpp src/efmi/small_kernels.h
  src/efmi/text_layout.cpp src/efmi/text_layout.h
  src/efmi/file_version.cpp src/efmi/file_version.h
  src/efmi/weighted_bones.cpp src/efmi/weighted_bones.h
  src/efmi/views.cpp

  src/script/program.h src/script/symbols.h src/script/functions.h
  src/script/material_fields.h
  src/script/scripts.cpp src/script/scripts.h src/script/animation.cpp
  src/script/options.cpp src/script/options.h
  src/script/replace_file.cpp src/script/replace_file.h
  src/script/mods_shortcut.cpp src/script/mods_shortcut.h
  src/script/virtual_key.cpp src/script/virtual_key.h
  src/script/key_latch.cpp src/script/key_latch.h
  src/script/reload.cpp src/script/reload.h
  src/script/syntax.h
  src/control/protocol.cpp src/control/protocol.h
  src/control/pipe.cpp src/control/pipe.h

  src/script/compiler/compile_commands.cpp
  src/script/compiler/clear.cpp
  src/script/compiler/graphics_pass.cpp
  src/script/compiler/skeleton.cpp
  src/script/compiler/weighted.cpp
  src/script/compiler/shape.cpp
  src/script/compiler/proportions.cpp
  src/script/compiler/follow.cpp
  src/script/compiler/menu.cpp
  src/script/compiler/menu_palette.cpp
  src/script/compiler/menu_actions.cpp
  src/script/compiler/compiler.h
  src/script/compiler/entries.cpp src/script/compiler/entries.h
  src/script/draw_match.h src/script/draw_match.cpp
  src/script/compiler/recursive.cpp src/script/compiler/recursive.h
  src/script/compiler/phases.cpp
  src/script/compiler/keys.cpp src/script/vm/keys.cpp
  src/script/vm/ranges.cpp
  src/script/compiler/loader.cpp
  src/script/compiler/iterations.cpp
  src/script/compiler/material.cpp
  src/script/compiler/parser.cpp
  src/script/compiler/sections.cpp
  src/script/compiler/shader_rules.cpp
  src/script/compiler/shader_override.cpp
  src/script/compiler/mask_rule.cpp
  src/script/compiler/dxbc_tokens.h src/script/compiler/fade_rule.cpp
  src/script/compiler/single_rule.cpp
  src/script/compiler/normal_gate.cpp
  src/script/compiler/material_rule.cpp src/script/compiler/material_routes.cpp
  src/script/compiler/material_ops.cpp
  src/script/compiler/vertex_signature.cpp
  src/script/compiler/translucency.cpp
  src/script/compiler/target.h

  src/script/vm/bindings.cpp
  src/script/vm/draw.cpp
  src/script/vm/emit.cpp
  src/script/vm/clear.cpp
  src/script/vm/indirect.cpp
  src/script/vm/active_graphics.cpp
  src/script/vm/evaluate.cpp
  src/script/vm/interpreter.cpp
  src/script/vm/texture_checks.cpp
  src/script/vm/machine.h
  src/script/vm/material.cpp
  src/script/vm/legacy_material.cpp
  src/script/vm/overlay.cpp
  src/script/vm/skeleton.cpp
  src/script/vm/rolling_draw.cpp src/script/vm/rolling_draw.h
  src/script/vm/pose_links.cpp
  src/script/vm/identity.cpp
  src/script/vm/instance_routes.cpp
  src/script/vm/shape.cpp
  src/script/vm/quantized_shape.cpp
  src/script/vm/proportions.cpp
  src/script/vm/frame_streams.cpp src/script/vm/frame_streams.h
  src/script/vm/follow.cpp
  src/script/redirect.h src/script/vm/redirect.cpp
  src/script/vm/menu.cpp
  src/script/vm/menu_palette.cpp
  src/script/vm/control.cpp
  src/script/vm/persistence.cpp
  src/script/vm/pools.cpp
  src/script/vm/resources.cpp
)
target_link_libraries(efrules PRIVATE windowscodecs ole32 advapi32 pcre2-8-static)
target_include_directories(efrules PUBLIC src)

add_library(efruntime STATIC
  src/uid/service.cpp src/uid/service.h
  src/uid/hud.cpp src/uid/hud.h
  src/uid/panels.cpp src/uid/panels.h
  src/uid/unity.h src/uid/unity_api.cpp src/uid/unity_scene.cpp
  src/game/il2cpp.cpp src/game/il2cpp.h
  src/game/lod_lock.cpp src/game/lod_lock.h
  src/game/camera.cpp src/game/camera.h
  src/game/close_view.h src/game/close_view_runtime.cpp src/game/close_view_runtime.h
  src/game/squad_fx.cpp src/game/squad_fx.h
  src/game/world_tick.cpp
  src/game/crash_upload.cpp src/game/crash_upload.h

  src/shader/cutout.cpp
  src/shader/shadow_coverage.cpp
  src/shader/discard.cpp src/shader/discard.h
  src/shader/depth_uv.cpp src/shader/depth_uv.h
  src/shader/vertex_passthrough.cpp src/shader/vertex_passthrough.h
  src/shader/vertex_uv_edit.cpp src/shader/vertex_uv_edit.h
  src/shader/fragment.cpp src/shader/fragment.h
  src/shader/graphics.cpp src/shader/graphics.h
  src/shader/glow.cpp
  src/shader/glow_input.cpp src/shader/glow_input.h
  src/shader/hlsl.cpp
  src/shader/native_fragment.cpp
  src/shader/mask_patch.cpp src/shader/mask_patch.h
  src/shader/patch.cpp src/shader/patch.h
  src/shader/predicates.cpp src/shader/predicates.h
  src/shader/pixel_inputs.cpp
  src/shader/lod_copy.cpp
  src/shader/sample_usage.cpp
  src/shader/regex.cpp src/shader/regex.h
  src/shader/rain.cpp src/shader/rain.h
  src/shader/camera_fade.cpp src/shader/camera_fade.h
  src/shader/postfx.cpp src/shader/postfx.h
  src/shader/postfx_scene.cpp src/shader/postfx_scene.h
  src/shader/sample_graph.h
  src/shader/single_shadow.cpp src/shader/single_shadow.h
  src/shader/normal_gate.cpp src/shader/normal_gate.h
  src/shader/reflection.cpp
  src/shader/shader.h
  src/shader/source.cpp

  src/compute/context.h
  src/compute/iterations.cpp
  src/compute/iteration_storage.cpp
  src/compute/file_textures.cpp src/compute/file_textures.h
  src/compute/dispatch.cpp
  src/compute/dispatch_cache.h
  src/compute/parameter_reads.cpp src/compute/parameter_reads.h
  src/compute/image_upload.cpp
  src/compute/input_buffers.cpp
  src/compute/kernels.cpp src/compute/kernels.h
  src/compute/programs.cpp

  src/vulkan/api.h
  src/vulkan/analysis/hunting.h src/vulkan/analysis/hunting.cpp
  src/vulkan/analysis/temporary_capture.cpp src/vulkan/analysis/temporary_capture.h
  src/vulkan/analysis/resources.cpp
  src/vulkan/analysis/colour_output.cpp src/vulkan/analysis/colour_output.h
  src/vulkan/analysis/indirect_capture.cpp src/vulkan/analysis/indirect_capture.h
  src/vulkan/analysis/luminance_capture.cpp src/vulkan/analysis/luminance_capture.h
  src/vulkan/analysis/luminance_shader.h
  src/vulkan/command_buffers.cpp
  src/vulkan/device.cpp
  src/vulkan/hooks.h
  src/vulkan/loader.cpp
  src/vulkan/recording.cpp src/vulkan/recording.h
  src/vulkan/runtime.h
  src/vulkan/runtime_state.h
  src/vulkan/slot.h
  src/vulkan/submission.cpp

  src/vulkan/resources/buffers.cpp src/vulkan/resources/buffers.h
  src/vulkan/resources/texel_views.cpp src/vulkan/resources/texel_views.h
  src/vulkan/resources/descriptors.cpp src/vulkan/resources/descriptors.h
  src/vulkan/resources/images.cpp src/vulkan/resources/images.h
  src/vulkan/resources/index_tracking.cpp src/vulkan/resources/index_tracking.h
  src/vulkan/resources/inline_bytes.cpp src/vulkan/resources/inline_bytes.h
  src/vulkan/resources/index_uploads.h
  src/vulkan/resources/textures.cpp src/vulkan/resources/textures.h
  src/vulkan/resources/upload_ranges.h

  src/vulkan/draw/bindings.cpp
  src/vulkan/draw/buffer_ref.cpp src/vulkan/draw/buffer_ref.h
  src/vulkan/draw/custom_state.cpp src/vulkan/draw/custom_state.h
  src/vulkan/draw/depth_probe.h
  src/vulkan/draw/effects.cpp
  src/vulkan/draw/graphics_cache.h src/vulkan/draw/graphics_cache.cpp
  src/vulkan/draw/indexed_draw.cpp
  src/vulkan/draw/scripted_draw.cpp src/vulkan/draw/vertex_draw.cpp
  src/vulkan/draw/shader_commands.cpp
  src/vulkan/draw/pose_gate.cpp src/vulkan/draw/pose_gate.h
  src/vulkan/draw/indirect.cpp src/vulkan/draw/indirect.h
  src/vulkan/draw/materials.cpp
  src/vulkan/draw/mesh_cache.h
  src/vulkan/draw/packet.cpp src/vulkan/draw/packet.h
  src/vulkan/draw/pipelines.cpp
  src/vulkan/draw/pipeline_snapshot.cpp src/vulkan/draw/pipeline_snapshot.h
  src/vulkan/draw/variants.cpp src/vulkan/draw/variants.h
  src/vulkan/draw/variant_warmup.cpp src/vulkan/draw/variant_warmup.h
  src/vulkan/draw/reload.cpp
  src/vulkan/ttl/compositor.cpp src/vulkan/ttl/compositor.h src/vulkan/ttl/shader.h
  src/vulkan/ttl/sequence.cpp src/vulkan/ttl/sequence.h src/vulkan/ttl/pass.h
  src/vulkan/draw/pipeline_recipe.h src/vulkan/draw/raster.h src/vulkan/draw/raster.cpp
  src/vulkan/ttl/replay.h src/vulkan/ttl/replay.cpp
  src/vulkan/ttl/replay_input.cpp src/vulkan/ttl/replay_pipeline.cpp
  src/vulkan/ttl/replay_registration.cpp
  src/vulkan/ttl/sampler_cache.h src/vulkan/ttl/sampler_cache.cpp
  src/vulkan/ttl/replay_sets.cpp
  src/vulkan/draw/restore_trace.cpp src/vulkan/draw/restore_trace.h src/vulkan/draw/restore_gate.h
  src/vulkan/ttl/restore.h src/vulkan/ttl/restore.cpp src/vulkan/ttl/restore_bindings.cpp
  src/vulkan/ttl/reserve.h src/vulkan/ttl/reserve.cpp src/vulkan/ttl/reserve_sets.cpp
  src/vulkan/ttl/live.h src/vulkan/ttl/live_capture.cpp src/vulkan/ttl/live_boundary.cpp
  src/vulkan/ttl/live_device.h src/vulkan/ttl/live_device.cpp src/vulkan/ttl/live_target.cpp
  src/vulkan/ttl/live_resources.cpp src/vulkan/ttl/pending.h src/vulkan/ttl/pending.cpp
  src/vulkan/ttl/capture.cpp src/vulkan/ttl/capture.h src/vulkan/ttl/capture_internal.h
  src/vulkan/ttl/capture_mask.cpp src/vulkan/ttl/capture_targets.cpp
  src/vulkan/ttl/layers.cpp src/vulkan/ttl/layers.h
  src/vulkan/ttl/tile.cpp src/vulkan/ttl/tile.h src/vulkan/ttl/tile_copy.cpp src/vulkan/ttl/tile_shader.cpp
  src/vulkan/draw/pose_sample.h
  src/vulkan/draw/render_targets.cpp
  src/vulkan/draw/sampling.cpp
  src/vulkan/draw/state.h

  src/vulkan/frame/activity.h
  src/vulkan/frame/control.cpp src/vulkan/frame/control.h
  src/vulkan/frame/diagnostics.cpp src/vulkan/frame/diagnostics.h
  src/vulkan/frame/frame.cpp src/vulkan/frame/frame.h src/vulkan/frame/reload.cpp
  src/vulkan/frame/frame_clock.h src/vulkan/frame/frame_costs.h
  src/vulkan/frame/frame_trace.h
  src/vulkan/frame/menu_renderer.cpp
  src/vulkan/frame/menu_input.cpp src/vulkan/frame/menu_input.h
  src/vulkan/frame/key_input.cpp src/vulkan/frame/key_input.h
  src/vulkan/frame/gamepads.cpp src/vulkan/frame/gamepads.h
  src/vulkan/frame/private_renderer.cpp src/vulkan/frame/private_renderer.h
  src/vulkan/frame/private_layers.cpp src/vulkan/frame/private_layers.h
  src/vulkan/frame/overlay_bindings.cpp src/vulkan/frame/overlay_bindings.h
  src/vulkan/frame/overlay_targets.cpp src/vulkan/frame/overlay_targets.h
  src/vulkan/frame/menu_shader.h
  src/vulkan/frame/memory_budget.cpp src/vulkan/frame/memory_budget.h
  src/vulkan/frame/metrics.cpp src/vulkan/frame/metrics.h
  src/vulkan/frame/cutout_misses.h src/vulkan/frame/cutout_misses.cpp
  src/vulkan/frame/glow_misses.h src/vulkan/frame/glow_misses.cpp
  src/vulkan/draw/depth_cutout.cpp src/vulkan/draw/depth_cutout.h
  src/vulkan/draw/mask_input.cpp
  src/vulkan/draw/custom_pipeline.cpp src/vulkan/draw/variant_build.h
  src/vulkan/draw/constant_blend.h src/vulkan/draw/constant_blend.cpp
  src/vulkan/draw/hdr_twin.cpp src/vulkan/draw/hdr_twin.h
  src/vulkan/frame/surface.cpp src/vulkan/frame/surface.h
  src/vulkan/frame/streamline.cpp src/vulkan/frame/streamline.h
  src/vulkan/frame/hdr_output.cpp src/vulkan/frame/hdr_output.h src/vulkan/frame/hdr_shader.h
  src/vulkan/frame/hdr_scene.cpp src/vulkan/frame/hdr_scene.h
  src/vulkan/frame/text_shader.h

  src/vulkan/ui/probe.cpp src/vulkan/ui/probe.h
)
string(SUBSTRING "${REV_COMMIT}" 0 12 REV_SHORT)
set_source_files_properties(src/vulkan/loader.cpp PROPERTIES COMPILE_DEFINITIONS "EF_BUILD=\"1.1.0.${REVISION} ${REV_SHORT}\"")
target_compile_definitions(efruntime PRIVATE ENABLE_HLSL VK_NO_PROTOTYPES)
target_include_directories(efruntime PRIVATE vendor/glslang vendor/SPIRV-Headers/include)
target_include_directories(efruntime PUBLIC vendor/Vulkan-Headers/include)
target_link_libraries(efruntime
  PUBLIC efrules
  PRIVATE minhook reflect glslang glslang-default-resource-limits SPIRV SPIRV-Tools-opt pcre2-8-static comctl32 dinput8 dxguid bcrypt
)

if(MSVC)
  target_compile_options(efrules PRIVATE /MP4)
  target_compile_options(efruntime PRIVATE /MP4)
endif()

add_library(efvulkan SHARED
  src/bootstrap/entry.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
)
set_target_properties(efvulkan PROPERTIES OUTPUT_NAME efmr)
target_link_libraries(efvulkan PRIVATE efruntime user32)

# Starts the game and loads efmr.dll into it.
add_executable(efmr_loader WIN32
  src/loader/main.cpp src/loader/loader.manifest
  "${CMAKE_CURRENT_BINARY_DIR}/loader_version.rc"
)
set_target_properties(efmr_loader PROPERTIES OUTPUT_NAME EFMRLoader)
target_link_libraries(efmr_loader PRIVATE shell32)

foreach(lib IN ITEMS efrules efruntime efvulkan efmr_loader)
  get_target_property(files ${lib} SOURCES)
  list(FILTER files INCLUDE REGEX "^src/")
  source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/src" FILES ${files})
endforeach()

enable_testing()
foreach(test IN ITEMS uid_visibility uid_legacy uid_controller rig rig_identity rig_script rig_batch rig_lookup identity_components wide_identity instance_routes route_pose route_inline confirmed weighted_rig pose_status bind_correction shape_key sparse_shape quantized_shape proportions follow menu menu_state menu_pointer text_layout camera squad_slots world_tick hdr_math key_latch unprovided)
  add_executable(${test}_tests tests/${test}.cpp)
  target_link_libraries(${test}_tests PRIVATE efrules)
  add_test(NAME ${test} COMMAND ${test}_tests)
endforeach()
add_executable(uid_unity_tests tests/uid_unity.cpp)
target_link_libraries(uid_unity_tests PRIVATE efruntime)
add_test(NAME uid_unity COMMAND uid_unity_tests)
add_executable(hook_probe_tests tests/hook_probe.cpp)
target_link_libraries(hook_probe_tests PRIVATE efruntime user32)
add_test(NAME hook_probe COMMAND hook_probe_tests)
add_executable(rolling_draw_tests tests/rolling_draw.cpp)
target_link_libraries(rolling_draw_tests PRIVATE efrules)
add_test(NAME rolling_draw COMMAND rolling_draw_tests)
add_executable(pose_gate_tests tests/pose_gate.cpp)
target_compile_definitions(pose_gate_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(pose_gate_tests PRIVATE efruntime user32)
add_test(NAME pose_gate COMMAND pose_gate_tests)
add_executable(variant_tests tests/variants.cpp)
target_compile_definitions(variant_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(variant_tests PRIVATE efruntime user32)
add_test(NAME variants COMMAND variant_tests)
add_executable(graphics_cache_tests tests/graphics_cache.cpp)
target_compile_definitions(graphics_cache_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(graphics_cache_tests PRIVATE efruntime)
add_test(NAME graphics_cache COMMAND graphics_cache_tests)
add_executable(constant_graphics_tests tests/constant_graphics.cpp tests/blend_case.h)
target_compile_definitions(constant_graphics_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(constant_graphics_tests PRIVATE efruntime user32)
add_test(NAME constant_graphics COMMAND constant_graphics_tests)
add_executable(image_binding_tests tests/image_binding.cpp)
target_compile_definitions(image_binding_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(image_binding_tests PRIVATE efruntime user32)
add_test(NAME image_binding COMMAND image_binding_tests)
foreach(test IN ITEMS vertex_uv depth_cutout cutout_report glow_report mask_rule fade_rule single_shadow material_rule normal_gate sample_usage)
  add_executable(${test}_tests tests/${test}.cpp)
  target_include_directories(${test}_tests PRIVATE vendor/SPIRV-Headers/include)
  target_compile_definitions(${test}_tests PRIVATE VK_NO_PROTOTYPES)
  target_link_libraries(${test}_tests PRIVATE efruntime SPIRV-Tools-static user32)
  add_test(NAME ${test} COMMAND ${test}_tests)
endforeach()
set_tests_properties(mask_rule fade_rule PROPERTIES TIMEOUT 10)
add_executable(residency_tests tests/residency.cpp)
target_compile_definitions(residency_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(residency_tests PRIVATE efruntime user32)
add_test(NAME residency COMMAND residency_tests)
add_executable(indirect_tests tests/indirect.cpp)
target_compile_definitions(indirect_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(indirect_tests PRIVATE efruntime user32)
add_test(NAME indirect COMMAND indirect_tests)
add_executable(shader_override_tests tests/shader_override.cpp)
target_link_libraries(shader_override_tests PRIVATE efrules)
add_test(NAME shader_override COMMAND shader_override_tests)
add_executable(texture_check_tests tests/texture_checks.cpp)
target_link_libraries(texture_check_tests PRIVATE efrules)
add_test(NAME texture_checks COMMAND texture_check_tests)
add_executable(active_graphics_tests tests/active_graphics.cpp)
target_link_libraries(active_graphics_tests PRIVATE efrules)
add_test(NAME active_graphics COMMAND active_graphics_tests)
add_executable(ttl_reserve_tests tests/ttl_reserve.cpp tests/reserve_dispatch.h tests/restore_fixture.h)
target_compile_definitions(ttl_reserve_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(ttl_reserve_tests PRIVATE efruntime user32)
add_test(NAME ttl_reserve COMMAND ttl_reserve_tests)
add_executable(ttl_live_tests tests/ttl_live.cpp)
target_compile_definitions(ttl_live_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(ttl_live_tests PRIVATE efruntime user32)
add_test(NAME ttl_live COMMAND ttl_live_tests)
add_executable(hunting_tests tests/hunting.cpp)
target_compile_definitions(hunting_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(hunting_tests PRIVATE efruntime user32)
add_test(NAME hunting COMMAND hunting_tests)
add_executable(menu_script_tests tests/menu_script.cpp)
target_link_libraries(menu_script_tests PRIVATE efruntime)
add_test(NAME menu_script COMMAND menu_script_tests)
add_executable(menu_actions_tests tests/menu_actions.cpp)
target_link_libraries(menu_actions_tests PRIVATE efrules)
add_test(NAME menu_actions COMMAND menu_actions_tests)
add_executable(menu_drag_tests tests/menu_drag.cpp)
target_link_libraries(menu_drag_tests PRIVATE efrules)
add_test(NAME menu_drag COMMAND menu_drag_tests)
add_executable(menu_visual_tests tests/menu_visuals.cpp)
target_link_libraries(menu_visual_tests PRIVATE efrules)
add_test(NAME menu_visuals COMMAND menu_visual_tests)
add_executable(surface_trace_tests tests/surface_trace.cpp)
target_compile_definitions(surface_trace_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(surface_trace_tests PRIVATE efruntime user32)
add_test(NAME surface_trace COMMAND surface_trace_tests)
add_executable(frame_costs_tests tests/frame_costs.cpp)
target_compile_definitions(frame_costs_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(frame_costs_tests PRIVATE efruntime user32)
add_test(NAME frame_costs COMMAND frame_costs_tests)
add_executable(predicate_tests tests/predicates.cpp)
target_link_libraries(predicate_tests PRIVATE efruntime)
add_test(NAME predicates COMMAND predicate_tests)
add_executable(copy_predicate_tests tests/copy_predicate.cpp)
target_link_libraries(copy_predicate_tests PRIVATE efruntime)
add_test(NAME copy_predicate COMMAND copy_predicate_tests)
add_executable(translucency_tests tests/translucency.cpp)
target_link_libraries(translucency_tests PRIVATE efruntime)
add_test(NAME translucency COMMAND translucency_tests)
add_executable(native_translucency_tests tests/native_translucency.cpp)
target_link_libraries(native_translucency_tests PRIVATE efruntime)
add_test(NAME native_translucency COMMAND native_translucency_tests)
add_executable(rule_tests tests/rules.cpp)
target_link_libraries(rule_tests PRIVATE efrules)
add_test(NAME rules COMMAND rule_tests)
add_executable(core_tests tests/core.cpp)
target_link_libraries(core_tests PRIVATE efrules)
add_test(NAME core COMMAND core_tests)
add_executable(weighted_bones_tests tests/weighted_bones.cpp)
target_link_libraries(weighted_bones_tests PRIVATE efrules)
add_test(NAME weighted_bones COMMAND weighted_bones_tests)
add_executable(head_field_tests tests/head_field.cpp)
target_link_libraries(head_field_tests PRIVATE efrules)
add_test(NAME head_field COMMAND head_field_tests)
add_executable(script_tests tests/script.cpp)
target_link_libraries(script_tests PRIVATE efrules)
add_test(NAME script COMMAND script_tests)
add_executable(iteration_tests tests/iterations.cpp)
target_link_libraries(iteration_tests PRIVATE efrules)
add_test(NAME iterations COMMAND iteration_tests)
add_executable(script_reload_tests tests/script_reload.cpp)
target_link_libraries(script_reload_tests PRIVATE efrules)
add_test(NAME script_reload COMMAND script_reload_tests)
set_tests_properties(script_reload PROPERTIES TIMEOUT 20)
add_executable(material_tests tests/materials.cpp)
target_link_libraries(material_tests PRIVATE efrules)
add_test(NAME materials COMMAND material_tests)
add_executable(entry_parts_tests tests/entry_parts.cpp)
target_link_libraries(entry_parts_tests PRIVATE efrules)
add_test(NAME entry_parts COMMAND entry_parts_tests)
add_executable(recursive_tests tests/recursive.cpp)
target_link_libraries(recursive_tests PRIVATE efrules)
add_test(NAME recursive COMMAND recursive_tests)
add_executable(command_phase_tests tests/command_phases.cpp)
target_link_libraries(command_phase_tests PRIVATE efrules)
add_test(NAME command_phases COMMAND command_phase_tests)
add_executable(region_tests tests/regions.cpp)
target_link_libraries(region_tests PRIVATE efrules)
add_test(NAME regions COMMAND region_tests)
add_executable(slot_range_tests tests/slot_ranges.cpp)
target_link_libraries(slot_range_tests PRIVATE efrules)
add_test(NAME slot_ranges COMMAND slot_range_tests)
add_executable(draw_match_tests tests/draw_match.cpp)
target_link_libraries(draw_match_tests PRIVATE efrules)
add_test(NAME draw_match COMMAND draw_match_tests)
add_executable(key_tests tests/keys.cpp)
target_link_libraries(key_tests PRIVATE efrules)
add_test(NAME keys COMMAND key_tests)
add_executable(material_state_tests tests/material_state.cpp)
target_link_libraries(material_state_tests PRIVATE efrules)
add_test(NAME material_state COMMAND material_state_tests)
add_executable(redirect_tests tests/redirect.cpp tests/redirect_probe.cpp tests/redirect_pixel.h)
target_link_libraries(redirect_tests PRIVATE efrules)
add_test(NAME redirect COMMAND redirect_tests)
add_executable(buffer_check_tests tests/buffer_checks.cpp)
target_link_libraries(buffer_check_tests PRIVATE efrules)
add_test(NAME buffer_checks COMMAND buffer_check_tests)
add_executable(script_clear_tests tests/script_clear.cpp)
target_link_libraries(script_clear_tests PRIVATE efrules)
add_test(NAME script_clear COMMAND script_clear_tests)
add_executable(menu_palette_tests tests/menu_palette.cpp)
target_link_libraries(menu_palette_tests PRIVATE efrules)
add_test(NAME menu_palette COMMAND menu_palette_tests)
add_executable(control_tests tests/control.cpp)
target_link_libraries(control_tests PRIVATE efrules)
add_test(NAME control COMMAND control_tests)
set_tests_properties(control PROPERTIES TIMEOUT 30)
add_executable(native_options_tests tests/native_options.cpp)
target_link_libraries(native_options_tests PRIVATE efrules)
add_test(NAME native_options COMMAND native_options_tests)
add_executable(proportion_controls_tests tests/proportion_controls.cpp)
target_link_libraries(proportion_controls_tests PRIVATE efrules)
add_test(NAME proportion_controls COMMAND proportion_controls_tests)
add_executable(script_indirect_tests tests/script_indirect.cpp)
target_link_libraries(script_indirect_tests PRIVATE efrules)
add_test(NAME script_indirect COMMAND script_indirect_tests)
add_executable(scene_motion_tests tests/scene_motion.cpp)
target_link_libraries(scene_motion_tests PRIVATE efrules)
add_test(NAME scene_motion COMMAND scene_motion_tests)
add_executable(ef_audit EXCLUDE_FROM_ALL tools/audit.cpp tools/material_report.h tools/shader_report.h
  tools/reload_report.h tools/scene_inputs.h tools/scene_motion.h tools/scene_report.h tools/text_report.h)
target_link_libraries(ef_audit PRIVATE efruntime)
add_executable(loader_game_stub tests/loader/game_stub.cpp)
add_executable(loader_parent_stub WIN32 tests/loader/parent_stub.cpp)
add_library(loader_probe SHARED tests/loader/probe.cpp)
add_executable(loader_tests tests/loader/loader.cpp)
add_dependencies(loader_tests efmr_loader loader_game_stub loader_parent_stub loader_probe)
add_test(NAME loader COMMAND loader_tests $<TARGET_FILE:efmr_loader> $<TARGET_FILE:loader_game_stub>
  $<TARGET_FILE:loader_parent_stub> $<TARGET_FILE:loader_probe>)
set_tests_properties(loader PROPERTIES TIMEOUT 120)
add_executable(dispatch_cache_tests tests/dispatch_cache.cpp)
target_link_libraries(dispatch_cache_tests PRIVATE efruntime)
add_test(NAME dispatch_cache COMMAND dispatch_cache_tests)
add_executable(shader_tests tests/shader.cpp)
target_link_libraries(shader_tests PRIVATE efruntime)
add_test(NAME shader COMMAND shader_tests)
add_executable(weather_tests tests/weather.cpp)
target_link_libraries(weather_tests PRIVATE efruntime SPIRV-Tools-static)
target_include_directories(weather_tests PRIVATE vendor/SPIRV-Headers/include)
add_test(NAME weather COMMAND weather_tests)
add_executable(rain_tests tests/rain.cpp)
target_link_libraries(rain_tests PRIVATE efruntime SPIRV-Tools-static)
target_include_directories(rain_tests PRIVATE vendor/SPIRV-Headers/include)
add_test(NAME rain COMMAND rain_tests)
add_executable(discard_tests tests/discard.cpp)
target_link_libraries(discard_tests PRIVATE efruntime SPIRV-Tools-static)
target_include_directories(discard_tests PRIVATE vendor/SPIRV-Headers/include)
add_test(NAME discard COMMAND discard_tests)
add_executable(camera_fade_tests tests/camera_fade.cpp tests/camera_fixture.h)
target_include_directories(camera_fade_tests PRIVATE vendor/SPIRV-Headers/include)
target_compile_definitions(camera_fade_tests PRIVATE VK_NO_PROTOTYPES)
target_link_libraries(camera_fade_tests PRIVATE efruntime SPIRV-Tools-static user32)
add_test(NAME camera_fade COMMAND camera_fade_tests)
add_executable(postfx_tests tests/postfx.cpp)
target_include_directories(postfx_tests PRIVATE vendor/SPIRV-Headers/include)
target_link_libraries(postfx_tests PRIVATE efruntime SPIRV-Tools-static)
add_test(NAME postfx COMMAND postfx_tests)
# Saved game programs for the HDR scene edit. Missing folders are skipped.
set(EF_HDR_SAMPLES "D:/ModRepair/EFMI/20261219-HdrCamVfx" CACHE PATH "Saved game shaders for the HDR scene tests")
add_executable(postfx_scene_tests tests/postfx_scene.cpp tests/postfx_scene_fixture.h)
target_include_directories(postfx_scene_tests PRIVATE vendor/SPIRV-Headers/include)
target_link_libraries(postfx_scene_tests PRIVATE efruntime SPIRV-Tools-static)
add_test(NAME postfx_scene COMMAND postfx_scene_tests "${EF_HDR_SAMPLES}/hdr/shaders" "${EF_HDR_SAMPLES}/capture/hunting")
add_test(NAME postfx_scene_corpus COMMAND postfx_scene_tests --corpus "${EF_HDR_SAMPLES}/shaders")
set_tests_properties(postfx_scene_corpus PROPERTIES TIMEOUT 600)
add_executable(ui_tests tests/ui.cpp)
target_link_libraries(ui_tests PRIVATE efruntime)
add_test(NAME ui COMMAND ui_tests)
add_library(crashsight_stub SHARED tests/crashsight_stub.cpp)
set_target_properties(crashsight_stub PROPERTIES OUTPUT_NAME CrashSight64
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/crash_upload_stub")
target_link_libraries(crashsight_stub PRIVATE ws2_32)
add_executable(crash_upload_tests tests/crash_upload.cpp)
target_link_libraries(crash_upload_tests PRIVATE efruntime minhook ws2_32)
add_dependencies(crash_upload_tests crashsight_stub)
add_test(NAME crash_upload COMMAND crash_upload_tests $<TARGET_FILE:crashsight_stub>)
add_test(NAME crash_upload_disabled COMMAND crash_upload_tests $<TARGET_FILE:crashsight_stub> --disabled)

option(EF_GPU_TEST "Exercise the runtime on an NVIDIA adapter with the Vulkan SDK" OFF)
if(EF_GPU_TEST)
  find_package(Vulkan REQUIRED COMPONENTS glslangValidator)
  target_compile_definitions(ef_audit PRIVATE EF_GPU_TEST)
  target_link_libraries(ef_audit PRIVATE Vulkan::Vulkan)
  add_executable(shader_declarations_tests tests/shader_declarations.cpp)
  target_link_libraries(shader_declarations_tests PRIVATE efruntime d3dcompiler)
  add_test(NAME shader_declarations COMMAND shader_declarations_tests)
  add_executable(gpu_tests tests/gpu.cpp tests/gpu_texel_fixture.h tests/glow_fixture.h tests/pose_gate_fixture.h tests/gpu_depth_fixture.h
    tests/indirect_capture_fixture.h tests/luminance_fixture.h tests/shader_override_fixture.h
    tests/target_binding_fixture.h
    tests/private_pass_fixture.h
    tests/gpu_blend_fixture.h tests/gpu_mesh_uv.h tests/mask_fixture.h tests/fade_fixture.h)
  target_link_libraries(gpu_tests PRIVATE efruntime Vulkan::Vulkan SPIRV-Tools-static)
  foreach(stage IN ITEMS vert frag)
    add_custom_command(TARGET gpu_tests POST_BUILD
      COMMAND Vulkan::glslangValidator -V "${CMAKE_CURRENT_SOURCE_DIR}/tests/triangle.${stage}"
      -o "${CMAKE_CURRENT_BINARY_DIR}/triangle.${stage}.spv")
  endforeach()
  add_test(NAME gpu COMMAND gpu_tests)
  add_test(NAME retained_texture COMMAND gpu_tests --retain)
  set_tests_properties(gpu retained_texture PROPERTIES RESOURCE_LOCK gpu_fixture)
  add_executable(ttl_compositor_tests tests/ttl_compositor.cpp
    tests/ttl_device.h tests/ttl_images.h tests/ttl_pixels.h)
  target_link_libraries(ttl_compositor_tests PRIVATE efruntime Vulkan::Vulkan)
  add_test(NAME ttl_compositor COMMAND ttl_compositor_tests)
  add_executable(ttl_capture_tests tests/ttl_capture.cpp tests/ttl_capture_inputs.h
    tests/ttl_capture_pixels.h tests/ttl_reuse.h tests/ttl_tiles.h tests/ttl_tile_images.h tests/ttl_tile_replay.h)
  target_link_libraries(ttl_capture_tests PRIVATE efruntime SPIRV-Tools-static Vulkan::Vulkan)
  add_test(NAME ttl_capture_shaders COMMAND ttl_capture_tests --cpu)
  add_test(NAME ttl_capture COMMAND ttl_capture_tests --gpu)
  add_executable(ttl_replay_tests tests/ttl_replay.cpp tests/replay_game.h
    tests/replay_data.h tests/replay_resources.h tests/replay_guards.h tests/replay_sets.h tests/replay_weather.h
    tests/replay_sampler.h tests/replay_batch.h tests/replay_batch_pixels.h
    tests/live_replay.h tests/live_composite.h)
  target_include_directories(ttl_replay_tests PRIVATE vendor/SPIRV-Headers/include)
  target_link_libraries(ttl_replay_tests PRIVATE efruntime SPIRV-Tools-static Vulkan::Vulkan user32)
  add_test(NAME ttl_replay_input COMMAND ttl_replay_tests --cpu)
  add_test(NAME ttl_replay COMMAND ttl_replay_tests --gpu)
  # The test explicitly enables core and synchronization validation. Isolate
  # unrelated, potentially stale third-party overlay manifests in its process.
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ttl-empty-implicit")
  set_tests_properties(ttl_compositor ttl_capture ttl_replay PROPERTIES RESOURCE_LOCK gpu_fixture
    ENVIRONMENT "VK_IMPLICIT_LAYER_PATH=${CMAKE_CURRENT_BINARY_DIR}/ttl-empty-implicit"
    ENVIRONMENT_MODIFICATION "VK_INSTANCE_LAYERS=unset:"
    FAIL_REGULAR_EXPRESSION "Validation Error|VUID-" TIMEOUT 35)
  if(DEFINED ENV{VULKAN_SDK})
    set_property(TEST ttl_compositor ttl_capture ttl_replay APPEND PROPERTY ENVIRONMENT "VK_LAYER_PATH=$ENV{VULKAN_SDK}/Bin")
  endif()
  add_executable(present_tests tests/present.cpp tests/overlay_fixture.h tests/present_layers.h tests/present_palette.h)
  target_link_libraries(present_tests PRIVATE efruntime Vulkan::Vulkan user32)
  add_test(NAME present COMMAND present_tests)
  add_test(NAME native_present COMMAND present_tests --native)
  add_test(NAME palette_present COMMAND present_tests --palette)
  add_test(NAME layered_present COMMAND present_tests --layers)
  set_tests_properties(layered_present PROPERTIES PASS_REGULAR_EXPRESSION "Layered overlay textures=3 instances=2 firstVertex=7 firstInstance=3")
  add_test(NAME multipass_present COMMAND present_tests --passes)
  set_tests_properties(multipass_present PROPERTIES PASS_REGULAR_EXPRESSION "Two private layers with feedback rejection and clear recovery")
  add_executable(hdr_output_tests tests/hdr_output.cpp)
  target_link_libraries(hdr_output_tests PRIVATE efruntime Vulkan::Vulkan user32)
  add_test(NAME hdr_output COMMAND hdr_output_tests)
  add_test(NAME hdr_present COMMAND hdr_output_tests --present)
  add_executable(hdr_scene_tests tests/hdr_scene.cpp tests/postfx_scene_fixture.h)
  target_link_libraries(hdr_scene_tests PRIVATE efruntime Vulkan::Vulkan SPIRV-Tools-static user32)
  add_test(NAME hdr_scene COMMAND hdr_scene_tests)
  set_tests_properties(gpu retained_texture present native_present layered_present multipass_present palette_present
    hdr_present hdr_output hdr_scene PROPERTIES FAIL_REGULAR_EXPRESSION "Validation Error|VUID-|SYNC-HAZARD" TIMEOUT 35)
endif()
