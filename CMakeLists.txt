cmake_minimum_required(VERSION 3.22)
project(formwright VERSION 0.4.0 LANGUAGES C CXX)

include(CTest)
include(GNUInstallDirs)

option(FORMWRIGHT_WARNINGS_AS_ERRORS "Treat warnings in project-owned code as errors" ON)
option(FORMWRIGHT_ENABLE_ASAN_UBSAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(FORMWRIGHT_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(FORMWRIGHT_ENABLE_CLANG_TIDY "Run clang-tidy while compiling project-owned code" OFF)
option(FORMWRIGHT_BUILD_VIEWPORT "Build the SDL2/OpenGL viewport when dependencies are available" ON)
option(FORMWRIGHT_BUILD_OPENSUBDIV "Build the OpenSubdiv adapter when the dependency is available" ON)
option(FORMWRIGHT_BUILD_FUZZERS "Build libFuzzer targets (Clang only)" OFF)
option(FORMWRIGHT_WINDOWS_VIEWPORT_CONSOLE
  "Keep a console attached to the Windows viewport" OFF)

if(FORMWRIGHT_ENABLE_ASAN_UBSAN AND FORMWRIGHT_ENABLE_TSAN)
  message(FATAL_ERROR "ASan/UBSan and TSan must use separate builds")
endif()

add_library(formwright_project_options INTERFACE)
target_compile_features(formwright_project_options INTERFACE cxx_std_23)

add_library(formwright_project_warnings INTERFACE)
if(MSVC)
  target_compile_options(formwright_project_warnings INTERFACE /W4 /permissive-)
  if(FORMWRIGHT_WARNINGS_AS_ERRORS)
    target_compile_options(formwright_project_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(formwright_project_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow)
  if(FORMWRIGHT_WARNINGS_AS_ERRORS)
    target_compile_options(formwright_project_warnings INTERFACE -Werror)
  endif()
endif()

if(FORMWRIGHT_ENABLE_ASAN_UBSAN OR FORMWRIGHT_ENABLE_TSAN)
  if(MSVC)
    message(FATAL_ERROR "Selected sanitizer preset is not supported by this MSVC configuration")
  endif()
  if(FORMWRIGHT_ENABLE_ASAN_UBSAN)
    set(FORMWRIGHT_SANITIZERS "-fsanitize=address,undefined")
  else()
    set(FORMWRIGHT_SANITIZERS "-fsanitize=thread")
  endif()
  target_compile_options(formwright_project_options INTERFACE ${FORMWRIGHT_SANITIZERS} -fno-omit-frame-pointer)
  target_link_options(formwright_project_options INTERFACE ${FORMWRIGHT_SANITIZERS} -fno-omit-frame-pointer)
endif()

if(FORMWRIGHT_ENABLE_CLANG_TIDY)
  find_program(FORMWRIGHT_CLANG_TIDY clang-tidy REQUIRED)
  set(CMAKE_CXX_CLANG_TIDY "${FORMWRIGHT_CLANG_TIDY}")
endif()

# zstd as one file: decompression for .blend files Blender 3.0+ compressed,
# and both ways for large project payloads (format 15).
# Vendored C built on its own, without the project warning set.
add_library(formwright_zstd OBJECT third_party/zstd/zstd.c)
set_target_properties(formwright_zstd PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(formwright_zstd PRIVATE ZSTD_DISABLE_ASM)
# xatlas (MIT) for the Shift+U unwrap, also built on its own. Single-threaded,
# so an unwrap is deterministic and runs on the caller's thread alone.
add_library(formwright_xatlas OBJECT third_party/xatlas/xatlas.cpp)
set_target_properties(formwright_xatlas PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(formwright_xatlas PRIVATE XA_MULTITHREADED=0)

# The relief shader (src/shaders/surface_relief.glsl) as a C++ string for
# dcc::relief_glsl, which the viewport's mesh shader includes.
set(FORMWRIGHT_RELIEF_GLSL_INC ${CMAKE_CURRENT_BINARY_DIR}/generated/surface_relief_glsl.inc)
add_custom_command(OUTPUT ${FORMWRIGHT_RELIEF_GLSL_INC}
  COMMAND ${CMAKE_COMMAND} -DOUTPUT=${FORMWRIGHT_RELIEF_GLSL_INC}
          -DINPUTS=${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/surface_relief.glsl
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/surface_relief.glsl ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
  COMMENT "Embedding the surface relief shader"
  VERBATIM)
add_library(dcc_core src/core.cpp src/outliner_ops.cpp src/preview_io.cpp src/obj_io.cpp src/gltf_io.cpp src/scene_load.cpp src/third_party_impl.cpp
  src/tiled_image.cpp src/voxel_sculpt.cpp src/voxel_surface_paint.cpp src/voxel_material.cpp src/detail_maps.cpp src/surface_relief.cpp ${FORMWRIGHT_RELIEF_GLSL_INC} src/brush_materials.cpp src/brush_dynamics.cpp src/paint_pattern.cpp src/texture_set.cpp src/voxel_smart_material.cpp src/brush_image.cpp src/sculpt_session.cpp
  src/texture_paint.cpp src/uv_metrics.cpp src/uv_xatlas.cpp src/uv_merge.cpp src/uv_pack.cpp src/uv_strict.cpp src/mesh_decimate.cpp src/baking.cpp src/project.cpp
  src/paint_visibility.cpp src/paint_undo.cpp src/paint_coverage.cpp src/layer_filter.cpp src/remesh_cost.cpp src/ibl.cpp
  src/realtime_render.cpp src/evaluation_graph.cpp src/headless_render.cpp src/headless_reference.cpp src/brush_stroke.cpp src/color_picker.cpp src/number_edit.cpp src/rotation.cpp src/primitives.cpp
  src/gpu_paint_session.cpp src/voxel_sculpt_host.cpp
  src/voxel_sculpt_c_api.cpp src/sculpt_tuning.cpp
  src/sculpt_shapes.cpp src/stamp_import.cpp src/parallel_for.cpp src/material_graph.cpp src/json_value.cpp src/smart_material.cpp src/texture_export.cpp src/uv_bake.cpp src/retopo.cpp src/retopo_flow.cpp
  src/surface_mesh.cpp src/surface_sculpt.cpp src/sculpt_gesture.cpp src/surface_filter.cpp src/surface_symmetrize.cpp src/surface_regions.cpp src/mesh_edit.cpp src/plane_cut.cpp
  src/paint_binding.cpp src/paint_reproject.cpp src/path_trace.cpp src/path_trace_bvh.cpp
  src/path_trace_scene.cpp src/path_trace_shading.cpp src/path_trace_adaptive.cpp src/path_trace_light_tree.cpp
  src/path_trace_display.cpp src/path_trace_oidn.cpp src/composite.cpp src/world_graph.cpp src/world_graph_glsl.cpp src/world_graph_groups.cpp src/surface_graph.cpp
  src/path_trace_gpu_pack.cpp src/blend_file.cpp src/blend_io.cpp src/blend_impasto.cpp src/environment.cpp
  $<TARGET_OBJECTS:formwright_zstd> $<TARGET_OBJECTS:formwright_xatlas>
  src/session_record.cpp src/render_output.cpp)
set_target_properties(dcc_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
# OpenImageDenoise is opened at run time, never linked; see
# src/path_trace_oidn.cpp. This is only the first place it is looked for. A
# sibling Blender checkout's prebuilt library is used when one is present.
set(_formwright_blender_oidn
  "${CMAKE_CURRENT_SOURCE_DIR}/../blender/lib/linux_x64/openimagedenoise/lib/libOpenImageDenoise.so.2")
if(NOT WIN32 AND EXISTS "${_formwright_blender_oidn}")
  set(_formwright_oidn_default "${_formwright_blender_oidn}")
else()
  set(_formwright_oidn_default "")
endif()
set(FORMWRIGHT_OIDN_LIBRARY "${_formwright_oidn_default}" CACHE STRING
  "OpenImageDenoise shared library tried first at run time")
set_source_files_properties(src/path_trace_oidn.cpp PROPERTIES
  COMPILE_DEFINITIONS "FORMWRIGHT_OIDN_LIBRARY=\"${FORMWRIGHT_OIDN_LIBRARY}\"")
target_include_directories(dcc_core PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/xatlas ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(dcc_core SYSTEM PRIVATE third_party/earcut)
target_include_directories(dcc_core PUBLIC include)
find_package(Threads REQUIRED)
target_link_libraries(dcc_core PUBLIC formwright_project_options Threads::Threads ${CMAKE_DL_LIBS} PRIVATE formwright_project_warnings)
find_package(OpenEXR CONFIG REQUIRED)
if(TARGET OpenEXR::OpenEXR)
  target_link_libraries(dcc_core PUBLIC OpenEXR::OpenEXR)
else()
  target_link_libraries(dcc_core PUBLIC OpenEXR::IlmImf)
endif()
find_package(OpenColorIO CONFIG QUIET)
# Blender's local dependency bundle is useful for Linux development too.
if(NOT TARGET OpenColorIO::OpenColorIO AND NOT WIN32)
  set(_formwright_ocio_root "${CMAKE_CURRENT_SOURCE_DIR}/../blender/lib/linux_x64")
  find_path(FORMWRIGHT_OCIO_INCLUDE OpenColorIO/OpenColorIO.h HINTS "${_formwright_ocio_root}/opencolorio/include")
  find_library(FORMWRIGHT_OCIO_LIBRARY OpenColorIO HINTS "${_formwright_ocio_root}/opencolorio/lib")
  find_library(FORMWRIGHT_OCIO_IMATH Imath HINTS "${_formwright_ocio_root}/imath/lib" NO_DEFAULT_PATH)
  if(FORMWRIGHT_OCIO_INCLUDE AND FORMWRIGHT_OCIO_LIBRARY)
    add_library(OpenColorIO::OpenColorIO SHARED IMPORTED)
    set_target_properties(OpenColorIO::OpenColorIO PROPERTIES IMPORTED_LOCATION "${FORMWRIGHT_OCIO_LIBRARY}" INTERFACE_INCLUDE_DIRECTORIES "${FORMWRIGHT_OCIO_INCLUDE}")
    if(FORMWRIGHT_OCIO_IMATH)
      set_property(TARGET OpenColorIO::OpenColorIO PROPERTY INTERFACE_LINK_LIBRARIES "-Wl,--no-as-needed;${FORMWRIGHT_OCIO_IMATH};-Wl,--as-needed")
    endif()
  endif()
endif()
target_sources(dcc_core PRIVATE src/color_management.cpp src/render_exr.cpp src/render_export.cpp src/render_preferences.cpp src/composite_io.cpp src/cryptomatte.cpp)
if(TARGET OpenColorIO::OpenColorIO)
  target_link_libraries(dcc_core PUBLIC OpenColorIO::OpenColorIO)
  target_compile_definitions(dcc_core PRIVATE FORMWRIGHT_HAS_OCIO=1)
else()
  target_compile_definitions(dcc_core PRIVATE FORMWRIGHT_HAS_OCIO=0)
  message(STATUS "OpenColorIO not found: custom color configurations unavailable")
endif()
# The sculpt hot paths lean on inlining small vector helpers; MSVC's Release
# default (/Ob2) leaves them calls where GCC's -O3 does not.
if(MSVC)
  target_compile_options(dcc_core PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:/Ob3 /Oi>)
endif()

add_executable(formwright_cli src/cli.cpp)
target_link_libraries(formwright_cli PRIVATE dcc_core formwright_project_options formwright_project_warnings)
add_executable(formwright_render src/render_main.cpp)
target_link_libraries(formwright_render PRIVATE dcc_core formwright_project_options formwright_project_warnings)
add_executable(formwright_world src/world_main.cpp)
target_link_libraries(formwright_world PRIVATE dcc_core formwright_project_options formwright_project_warnings)

if(FORMWRIGHT_BUILD_FUZZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "FORMWRIGHT_BUILD_FUZZERS requires Clang with libFuzzer support")
  endif()
  # libFuzzer steers by coverage, and the parsers it is aimed at live in
  # dcc_core. Instrumenting only the harness left it fuzzing blind: a few
  # dozen edges however long it ran. fuzzer-no-link adds the coverage
  # hooks without a second main(). Pair this with FORMWRIGHT_ENABLE_ASAN_UBSAN
  # so a memory fault stops the run rather than passing unseen.
  target_compile_options(dcc_core PRIVATE -fsanitize=fuzzer-no-link)
  add_executable(formwright_fuzz_codec tests/fuzz_codec.cpp)
  target_link_libraries(formwright_fuzz_codec PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  target_compile_options(formwright_fuzz_codec PRIVATE -fsanitize=fuzzer)
  target_link_options(formwright_fuzz_codec PRIVATE -fsanitize=fuzzer)
  add_executable(formwright_fuzz_gltf tests/fuzz_interchange.cpp)
  target_compile_definitions(formwright_fuzz_gltf PRIVATE FORMWRIGHT_FUZZ_GLTF)
  target_link_libraries(formwright_fuzz_gltf PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  target_compile_options(formwright_fuzz_gltf PRIVATE -fsanitize=fuzzer)
  target_link_options(formwright_fuzz_gltf PRIVATE -fsanitize=fuzzer)
  add_executable(formwright_fuzz_obj tests/fuzz_interchange.cpp)
  target_link_libraries(formwright_fuzz_obj PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  target_compile_options(formwright_fuzz_obj PRIVATE -fsanitize=fuzzer)
  target_link_options(formwright_fuzz_obj PRIVATE -fsanitize=fuzzer)
endif()

if(FORMWRIGHT_BUILD_OPENSUBDIV)
  find_package(OpenSubdiv CONFIG QUIET)
  if(TARGET OpenSubdiv::osdCPU)
    set(FORMWRIGHT_OPENSUBDIV_TARGET OpenSubdiv::osdCPU)
  elseif(TARGET osdCPU)
    set(FORMWRIGHT_OPENSUBDIV_TARGET osdCPU)
  else()
    find_path(FORMWRIGHT_OPENSUBDIV_INCLUDE_DIR opensubdiv/far/topologyRefinerFactory.h)
    find_library(FORMWRIGHT_OPENSUBDIV_CPU_LIBRARY NAMES osdCPU)
    if(FORMWRIGHT_OPENSUBDIV_INCLUDE_DIR AND FORMWRIGHT_OPENSUBDIV_CPU_LIBRARY)
      add_library(formwright_opensubdiv_cpu UNKNOWN IMPORTED)
      set_target_properties(formwright_opensubdiv_cpu PROPERTIES
        IMPORTED_LOCATION "${FORMWRIGHT_OPENSUBDIV_CPU_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${FORMWRIGHT_OPENSUBDIV_INCLUDE_DIR}")
      set(FORMWRIGHT_OPENSUBDIV_TARGET formwright_opensubdiv_cpu)
    endif()
  endif()
  if(FORMWRIGHT_OPENSUBDIV_TARGET)
    add_library(dcc_opensubdiv src/opensubdiv.cpp)
    target_include_directories(dcc_opensubdiv PUBLIC include)
    target_link_libraries(dcc_opensubdiv PUBLIC dcc_core ${FORMWRIGHT_OPENSUBDIV_TARGET}
      formwright_project_options PRIVATE formwright_project_warnings)
  else()
    message(STATUS "OpenSubdiv adapter disabled: OpenSubdiv CPU library was not found")
  endif()
endif()

if(FORMWRIGHT_BUILD_VIEWPORT)
  find_package(OpenGL QUIET)
  find_package(GLEW QUIET)
  # SDL3 where it is installed -- its pen events are what give Linux and WSL
  # tablet pressure -- except on Windows, which keeps SDL2 and its native
  # WM_POINTER pen path. SDL2 everywhere else SDL3 is not found.
  if(NOT WIN32)
    find_package(SDL3 CONFIG QUIET)
  endif()
  if(SDL3_FOUND)
    set(FORMWRIGHT_SDL_TARGET SDL3::SDL3)
    set(FORMWRIGHT_USE_SDL3 1)
  else()
    find_package(SDL2 QUIET)
    set(FORMWRIGHT_SDL_TARGET SDL2::SDL2)
    set(FORMWRIGHT_USE_SDL3 0)
  endif()
  if(OpenGL_FOUND AND GLEW_FOUND AND (SDL3_FOUND OR SDL2_FOUND))
    message(STATUS "Viewport windowing: ${FORMWRIGHT_SDL_TARGET}")
    add_library(dcc_opengl_tiles src/opengl_tile_storage.cpp)
    target_include_directories(dcc_opengl_tiles PUBLIC include)
    target_link_libraries(dcc_opengl_tiles PUBLIC dcc_core PRIVATE OpenGL::GL GLEW::GLEW
      formwright_project_options formwright_project_warnings)
    # Material graphs on the GPU, one fragment pass per node.
    add_library(dcc_gpu_material src/gpu_material_graph.cpp)
    target_include_directories(dcc_gpu_material PUBLIC include)
    target_link_libraries(dcc_gpu_material PUBLIC dcc_core PRIVATE OpenGL::GL GLEW::GLEW
      formwright_project_options formwright_project_warnings)
    if(WIN32)
      configure_file(resources/formwright_viewport.manifest formwright_viewport.manifest COPYONLY)
      configure_file(resources/formwright_logo.ico formwright_logo.ico COPYONLY)
      configure_file(resources/formwright_logo_experimental.ico formwright_logo_experimental.ico COPYONLY)
      set_property(SOURCE resources/formwright_viewport.rc PROPERTY
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/formwright_viewport.manifest;${CMAKE_CURRENT_SOURCE_DIR}/resources/formwright_logo.ico;${CMAKE_CURRENT_SOURCE_DIR}/resources/formwright_logo_experimental.ico")
    endif()
    # The OpenGL tracer's fragment shader, joined from src/shaders into a C++
    # string. The body is shared with the Vulkan ray-query tracer.
    set(FORMWRIGHT_GL_TRACE_SHADER ${CMAKE_CURRENT_BINARY_DIR}/generated/gpu_path_trace_shader.inc)
    set(FORMWRIGHT_GL_TRACE_GLSL
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_gl_decl.glsl
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_head.glsl
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_bvh_gl.glsl
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_relief.glsl
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/surface_relief.glsl
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_body.glsl
      ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_gl_main.glsl)
    string(JOIN "," FORMWRIGHT_GL_TRACE_INPUTS ${FORMWRIGHT_GL_TRACE_GLSL})
    add_custom_command(OUTPUT ${FORMWRIGHT_GL_TRACE_SHADER}
      COMMAND ${CMAKE_COMMAND} -DOUTPUT=${FORMWRIGHT_GL_TRACE_SHADER}
              "-DINPUTS=${FORMWRIGHT_GL_TRACE_INPUTS}"
              -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
      DEPENDS ${FORMWRIGHT_GL_TRACE_GLSL} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_glsl.cmake
      COMMENT "Embedding the GPU tracer shader"
      VERBATIM)
    # The hardware tracer (src/vk_path_trace.cpp): Vulkan ray queries on
    # GPUs with ray-tracing cores, sharing its images with OpenGL through
    # Win32 memory handles. Headers, volk and glslang come from vcpkg.
    option(FORMWRIGHT_VULKAN_RT "Trace on ray-tracing hardware through Vulkan (Windows)" ON)
    set(FORMWRIGHT_HAS_VULKAN_RT OFF)
    if(FORMWRIGHT_VULKAN_RT AND WIN32)
      find_package(VulkanHeaders CONFIG QUIET)
      find_package(volk CONFIG QUIET)
      find_program(FORMWRIGHT_GLSLANG glslangValidator
        HINTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/glslang")
      if(VulkanHeaders_FOUND AND volk_FOUND AND FORMWRIGHT_GLSLANG)
        set(FORMWRIGHT_HAS_VULKAN_RT ON)
        set(FORMWRIGHT_RQ_SPIRV ${CMAKE_CURRENT_BINARY_DIR}/generated/path_trace_rq.spv.h)
        add_custom_command(OUTPUT ${FORMWRIGHT_RQ_SPIRV}
          COMMAND ${FORMWRIGHT_GLSLANG} -V --target-env vulkan1.2
                  -I${CMAKE_CURRENT_SOURCE_DIR}/src/shaders --vn kPathTraceRq
                  -o ${FORMWRIGHT_RQ_SPIRV}
                  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_rq.comp
          DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_rq.comp
                  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_head.glsl
                  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_body.glsl
                  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/path_trace_relief.glsl
                  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/surface_relief.glsl
          COMMENT "Compiling the ray-query tracer to SPIR-V")
      else()
        message(STATUS "Hardware ray tracing disabled: Vulkan headers, volk or glslangValidator missing")
      endif()
    endif()
    # UI text is rasterized by FreeType from fonts compiled into the binary.
    find_package(Freetype REQUIRED)
    set(FORMWRIGHT_UI_FONTS ${CMAKE_CURRENT_BINARY_DIR}/generated/ui_font_inter.inc
                          ${CMAKE_CURRENT_BINARY_DIR}/generated/ui_font_mono.inc)
    function(formwright_embed_font face_file symbol output)
      add_custom_command(OUTPUT ${output}
        COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/${face_file}
                -DOUTPUT=${output} -DNAME=${symbol}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_binary.cmake
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/${face_file}
                ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_binary.cmake
        COMMENT "Embedding ${face_file}"
        VERBATIM)
    endfunction()
    formwright_embed_font(Inter-Regular.ttf kInterTtf
                        ${CMAKE_CURRENT_BINARY_DIR}/generated/ui_font_inter.inc)
    formwright_embed_font(JetBrainsMonoNL-Regular.ttf kMonoTtf
                        ${CMAKE_CURRENT_BINARY_DIR}/generated/ui_font_mono.inc)
    # One Viewport class over several files, so an edit recompiles its own area
    # (see src/viewport_app.hpp) and a full build compiles them in parallel.
    set(FORMWRIGHT_VIEWPORT_SOURCES
      src/viewport.cpp src/viewport_events.cpp src/viewport_render.cpp src/viewport_ui.cpp
      src/viewport_workspace.cpp src/viewport_workspace_input.cpp src/viewport_panel_resize.cpp
      src/viewport_outliner.cpp src/viewport_uv.cpp src/viewport_uv_diagnostics.cpp src/viewport_bake.cpp src/viewport_retopo.cpp src/viewport_layers.cpp src/viewport_paint.cpp src/viewport_paint_coverage.cpp src/viewport_browser.cpp src/viewport_stamp_browser.cpp src/viewport_alpha_browser.cpp src/viewport_material_library.cpp src/viewport_sculpt.cpp
      src/viewport_gl.cpp src/viewport_support.cpp src/viewport_assets.cpp
      src/build_label.cpp
      src/viewport_confirm.cpp src/viewport_welcome.cpp src/viewport_onboarding.cpp src/viewport_loading.cpp src/viewport_record.cpp src/viewport_frame_capture.cpp src/viewport_replay.cpp src/viewport_path_trace.cpp src/gpu_path_trace.cpp src/gpu_trace_adaptive.cpp src/gpu_trace_resolve.cpp src/viewport_world.cpp src/viewport_sky.cpp src/viewport_node_editor.cpp src/viewport_memory.cpp src/viewport_agent.cpp src/viewport_agent_props.cpp src/viewport_contrib.cpp src/viewport_proposal.cpp
      ${FORMWRIGHT_GL_TRACE_SHADER}
      src/viewport_mesh_edit.cpp src/viewport_theme.cpp src/viewport_lookdev.cpp src/viewport_logo.cpp
      src/viewport_stats.cpp src/viewport_render_settings.cpp src/viewport_render_output.cpp src/viewport_render_preferences.cpp src/opengl_paint_resources.cpp src/crash_log.cpp
      src/ui_font.cpp ${FORMWRIGHT_UI_FONTS})
    if(WIN32 AND NOT FORMWRIGHT_WINDOWS_VIEWPORT_CONSOLE)
      add_executable(formwright_viewport WIN32 ${FORMWRIGHT_VIEWPORT_SOURCES} resources/formwright_viewport.rc)
      target_compile_definitions(formwright_viewport PRIVATE FORMWRIGHT_WINDOWS_GUI=1)
    else()
      add_executable(formwright_viewport ${FORMWRIGHT_VIEWPORT_SOURCES})
      if(WIN32)
        target_sources(formwright_viewport PRIVATE resources/formwright_viewport.rc)
      endif()
    endif()
    target_link_libraries(formwright_viewport PRIVATE dcc_core dcc_opengl_tiles dcc_gpu_material OpenGL::GL GLEW::GLEW ${FORMWRIGHT_SDL_TARGET}
      Freetype::Freetype
      formwright_project_options formwright_project_warnings)
    target_include_directories(formwright_viewport PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb ${CMAKE_CURRENT_BINARY_DIR}/generated)
    if(FORMWRIGHT_HAS_VULKAN_RT)
      target_sources(formwright_viewport PRIVATE src/vk_path_trace.cpp ${FORMWRIGHT_RQ_SPIRV})
      target_link_libraries(formwright_viewport PRIVATE Vulkan::Headers volk::volk_headers)
      target_compile_definitions(formwright_viewport PRIVATE FORMWRIGHT_VULKAN_RT=1)
    endif()
    target_compile_definitions(formwright_viewport PRIVATE
      FORMWRIGHT_RESOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    target_compile_definitions(formwright_viewport PRIVATE FORMWRIGHT_SDL3=${FORMWRIGHT_USE_SDL3})
    # Which release channel a build is, shown in the window title and the
    # status bar. Anything built from main is experimental; the stable build
    # (scripts/build_windows_native.ps1 -Channel stable) passes it empty.
    set(FORMWRIGHT_BUILD_LABEL "EXPERIMENTAL" CACHE STRING "Release channel label for the viewport")
    # On build_label.cpp alone, so changing it recompiles one file.
    set_property(SOURCE src/build_label.cpp APPEND PROPERTY
      COMPILE_DEFINITIONS FORMWRIGHT_BUILD_LABEL="${FORMWRIGHT_BUILD_LABEL}")
    # The .exe icon (taskbar, Start menu, Explorer) follows the channel too.
    if(WIN32 AND NOT FORMWRIGHT_BUILD_LABEL STREQUAL "")
      set_property(SOURCE resources/formwright_viewport.rc APPEND PROPERTY
        COMPILE_DEFINITIONS FORMWRIGHT_EXPERIMENTAL_ICON)
    endif()
    if(WIN32)
      target_link_libraries(formwright_viewport PRIVATE user32 dwmapi psapi dxgi dbghelp)
      if(MSVC)
        # The resource file embeds the DPI-aware application manifest.
        target_link_options(formwright_viewport PRIVATE /MANIFEST:NO)
        # PDBs, so the crash log (src/crash_log.cpp) names functions. They
        # change no code: /OPT:REF and /OPT:ICF keep Release's linking.
        target_compile_options(formwright_viewport PRIVATE $<$<CONFIG:Release>:/Zi>)
        target_compile_options(dcc_core PRIVATE $<$<CONFIG:Release>:/Zi>)
        target_link_options(formwright_viewport PRIVATE
          $<$<CONFIG:Release>:/DEBUG:FULL /OPT:REF /OPT:ICF>)
      endif()
    endif()
  else()
    message(STATUS "Viewport disabled: SDL3 or SDL2, OpenGL, and GLEW development packages are required")
  endif()
endif()

if(BUILD_TESTING)
  if(TARGET formwright_viewport)
    add_executable(dcc_paint_composite_gpu_tests tests/test_paint_composite_gpu.cpp)
    target_link_libraries(dcc_paint_composite_gpu_tests PRIVATE dcc_core OpenGL::GL GLEW::GLEW ${FORMWRIGHT_SDL_TARGET}
      formwright_project_options formwright_project_warnings)
    target_include_directories(dcc_paint_composite_gpu_tests PRIVATE src)
    target_compile_definitions(dcc_paint_composite_gpu_tests PRIVATE FORMWRIGHT_SDL3=${FORMWRIGHT_USE_SDL3})
    if(FORMWRIGHT_USE_SDL3)
      add_executable(dcc_pen_input_tests tests/test_pen_input.cpp)
      target_link_libraries(dcc_pen_input_tests PRIVATE SDL3::SDL3 formwright_project_options formwright_project_warnings)
      target_include_directories(dcc_pen_input_tests PRIVATE src)
      target_compile_definitions(dcc_pen_input_tests PRIVATE FORMWRIGHT_SDL3=1)
      add_test(NAME viewport.sdl3_pen COMMAND dcc_pen_input_tests)
    endif()
    add_executable(dcc_gpu_path_trace_tests tests/test_gpu_path_trace.cpp src/gpu_path_trace.cpp src/gpu_trace_adaptive.cpp src/gpu_trace_resolve.cpp src/crash_log.cpp
      ${FORMWRIGHT_GL_TRACE_SHADER})
    target_link_libraries(dcc_gpu_path_trace_tests PRIVATE dcc_core OpenGL::GL GLEW::GLEW ${FORMWRIGHT_SDL_TARGET}
      formwright_project_options formwright_project_warnings)
    target_include_directories(dcc_gpu_path_trace_tests PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}/generated)
    if(FORMWRIGHT_HAS_VULKAN_RT)
      target_sources(dcc_gpu_path_trace_tests PRIVATE src/vk_path_trace.cpp ${FORMWRIGHT_RQ_SPIRV})
      target_link_libraries(dcc_gpu_path_trace_tests PRIVATE Vulkan::Headers volk::volk_headers)
      target_compile_definitions(dcc_gpu_path_trace_tests PRIVATE FORMWRIGHT_VULKAN_RT=1)
    endif()
    target_compile_definitions(dcc_gpu_path_trace_tests PRIVATE FORMWRIGHT_SDL3=${FORMWRIGHT_USE_SDL3})
    if(WIN32)
      target_link_libraries(dcc_gpu_path_trace_tests PRIVATE dbghelp)
    endif()
    # Path tracer throughput on a real scene; run by hand, not by ctest.
    add_executable(dcc_gpu_trace_bench tests/bench_gpu_trace.cpp src/gpu_path_trace.cpp src/gpu_trace_adaptive.cpp src/gpu_trace_resolve.cpp src/crash_log.cpp
      ${FORMWRIGHT_GL_TRACE_SHADER})
    target_link_libraries(dcc_gpu_trace_bench PRIVATE dcc_core OpenGL::GL GLEW::GLEW ${FORMWRIGHT_SDL_TARGET}
      formwright_project_options formwright_project_warnings)
    target_include_directories(dcc_gpu_trace_bench PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}/generated)
    if(FORMWRIGHT_HAS_VULKAN_RT)
      target_sources(dcc_gpu_trace_bench PRIVATE src/vk_path_trace.cpp ${FORMWRIGHT_RQ_SPIRV})
      target_link_libraries(dcc_gpu_trace_bench PRIVATE Vulkan::Headers volk::volk_headers)
      target_compile_definitions(dcc_gpu_trace_bench PRIVATE FORMWRIGHT_VULKAN_RT=1)
    endif()
    target_compile_definitions(dcc_gpu_trace_bench PRIVATE FORMWRIGHT_SDL3=${FORMWRIGHT_USE_SDL3})
    if(WIN32)
      target_link_libraries(dcc_gpu_trace_bench PRIVATE dbghelp)
    endif()
    add_executable(dcc_world_graph_gpu_tests tests/test_world_graph_gpu.cpp)
    target_link_libraries(dcc_world_graph_gpu_tests PRIVATE dcc_core OpenGL::GL GLEW::GLEW ${FORMWRIGHT_SDL_TARGET} formwright_project_options formwright_project_warnings)
    target_include_directories(dcc_world_graph_gpu_tests PRIVATE src)
    target_compile_definitions(dcc_world_graph_gpu_tests PRIVATE FORMWRIGHT_SDL3=${FORMWRIGHT_USE_SDL3})
    add_test(NAME render.world_graph_gpu COMMAND dcc_world_graph_gpu_tests)
    set_tests_properties(render.world_graph_gpu PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME render.gpu_path_trace COMMAND dcc_gpu_path_trace_tests)
    set_tests_properties(render.gpu_path_trace PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME paint.gpu_composite COMMAND dcc_paint_composite_gpu_tests)
    add_executable(dcc_gpu_material_tests tests/test_gpu_material_graph.cpp)
    target_link_libraries(dcc_gpu_material_tests PRIVATE dcc_gpu_material dcc_core OpenGL::GL GLEW::GLEW ${FORMWRIGHT_SDL_TARGET}
      formwright_project_options formwright_project_warnings)
    target_include_directories(dcc_gpu_material_tests PRIVATE src)
    target_compile_definitions(dcc_gpu_material_tests PRIVATE FORMWRIGHT_SDL3=${FORMWRIGHT_USE_SDL3})
    add_test(NAME material.gpu_graph COMMAND dcc_gpu_material_tests
      ${CMAKE_CURRENT_SOURCE_DIR}/resources/materials)
    set_tests_properties(material.gpu_graph PROPERTIES SKIP_RETURN_CODE 77)
    set_tests_properties(paint.gpu_composite PROPERTIES SKIP_RETURN_CODE 77)
    # The GL driver leaks 112 bytes, allocated on its own threads from a
    # module it unloads before LeakSanitizer reports. No suppression can name
    # an unloaded module and __lsan_disable() is per-thread, so leak checking
    # is off for the two tests that open a GL context; ASan and UBSan still
    # check them.
    if(FORMWRIGHT_ENABLE_ASAN_UBSAN)
      set_tests_properties(paint.gpu_composite render.gpu_path_trace
        PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
    endif()
  endif()
  add_executable(dcc_viewport_input_tests tests/test_viewport_input.cpp)
  target_include_directories(dcc_viewport_input_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_viewport_input_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME viewport.input_routing COMMAND dcc_viewport_input_tests)
  add_executable(dcc_keymap_tests tests/test_keymap.cpp)
  target_compile_definitions(dcc_keymap_tests PRIVATE FORMWRIGHT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(dcc_keymap_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME viewport.keymap COMMAND dcc_keymap_tests)
  find_package(Threads REQUIRED)
  add_executable(dcc_core_tests tests/test_core.cpp)
  target_link_libraries(dcc_core_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME core.transactional_scene COMMAND dcc_core_tests)
  add_executable(dcc_journal_follow_tests tests/test_journal_follow.cpp)
  target_link_libraries(dcc_journal_follow_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME core.journal_follow COMMAND dcc_journal_follow_tests)
  add_executable(dcc_tiled_image_tests tests/test_tiled_image.cpp)
  target_link_libraries(dcc_tiled_image_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME image.tiled_rgba COMMAND dcc_tiled_image_tests)
  add_executable(dcc_property_tests tests/test_properties.cpp)
  target_link_libraries(dcc_property_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME core.generated_properties COMMAND dcc_property_tests)
  add_executable(dcc_concurrency_tests tests/test_concurrency.cpp)
  target_link_libraries(dcc_concurrency_tests PRIVATE dcc_core Threads::Threads
    formwright_project_options formwright_project_warnings)
  add_test(NAME core.synchronized_concurrency COMMAND dcc_concurrency_tests)
  add_executable(dcc_obj_io_tests tests/test_obj_io.cpp)
  target_link_libraries(dcc_obj_io_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME mesh.obj_io COMMAND dcc_obj_io_tests)
  add_executable(dcc_primitive_tests tests/test_primitives.cpp)
  target_link_libraries(dcc_primitive_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME mesh.primitives COMMAND dcc_primitive_tests)

  add_executable(dcc_paint_binding_tests tests/test_paint_binding.cpp)
  target_link_libraries(dcc_paint_binding_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.painted_binding COMMAND dcc_paint_binding_tests)
  add_executable(dcc_paint_reproject_tests tests/test_paint_reproject.cpp)
  target_link_libraries(dcc_paint_reproject_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.paint_reproject COMMAND dcc_paint_reproject_tests)
  add_executable(dcc_material_graph_tests tests/test_material_graph.cpp)
  target_link_libraries(dcc_material_graph_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.procedural_graph COMMAND dcc_material_graph_tests)
  add_executable(dcc_uv_bake_tests tests/test_uv_bake.cpp)
  target_link_libraries(dcc_uv_bake_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.uv_bake COMMAND dcc_uv_bake_tests)
  add_executable(dcc_retopo_tests tests/test_retopo.cpp)
  target_link_libraries(dcc_retopo_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME mesh.retopo COMMAND dcc_retopo_tests)
  add_executable(dcc_texture_export_tests tests/test_texture_export.cpp)
  target_link_libraries(dcc_texture_export_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.export_presets COMMAND dcc_texture_export_tests)
  add_executable(dcc_smart_material_tests tests/test_smart_material.cpp)
  target_link_libraries(dcc_smart_material_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.smart_material COMMAND dcc_smart_material_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/resources/smart_materials)
  add_executable(dcc_scene_bridge_tests tests/test_scene_bridge.cpp)
  target_link_libraries(dcc_scene_bridge_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME viewport.scene_bridge COMMAND dcc_scene_bridge_tests)
  add_executable(dcc_texture_pipeline_tests tests/test_texture_pipeline.cpp)
  target_link_libraries(dcc_texture_pipeline_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.texture_pipeline COMMAND dcc_texture_pipeline_tests)
  # This fixture uses a deliberately stable set of files under the shared
  # system temp directory to exercise backup/recovery semantics. Keep it out
  # of parallel ctest runs so another process cannot observe its intermediate
  # replacement files.
  set_tests_properties(material.texture_pipeline PROPERTIES RUN_SERIAL TRUE)
  add_executable(dcc_uv_unwrap_tests tests/test_uv_unwrap.cpp)
  target_link_libraries(dcc_uv_unwrap_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  # The million-triangle timing only means anything with the optimizer on.
  target_compile_definitions(dcc_uv_unwrap_tests PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:FORMWRIGHT_OPTIMIZED_BUILD=1>)
  add_test(NAME material.uv_unwrap COMMAND dcc_uv_unwrap_tests)
  add_executable(dcc_mesh_decimate_tests tests/test_mesh_decimate.cpp)
  target_link_libraries(dcc_mesh_decimate_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.mesh_decimate COMMAND dcc_mesh_decimate_tests)
  add_test(NAME sculpt.mesh_decimate_speed COMMAND dcc_mesh_decimate_tests speed)
  set_tests_properties(sculpt.mesh_decimate_speed PROPERTIES LABELS perf RUN_SERIAL TRUE)
  add_executable(dcc_uv_strict_tests tests/test_uv_strict.cpp)
  target_link_libraries(dcc_uv_strict_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME material.uv_strict COMMAND dcc_uv_strict_tests)
  add_executable(dcc_session_record_tests tests/test_session_record.cpp)
  target_link_libraries(dcc_session_record_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME record.session_log COMMAND dcc_session_record_tests)
  add_executable(dcc_uv_island_tests tests/test_uv_islands.cpp)
  target_link_libraries(dcc_uv_island_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  target_compile_definitions(dcc_uv_island_tests PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:FORMWRIGHT_OPTIMIZED_BUILD=1>)
  add_test(NAME material.uv_islands COMMAND dcc_uv_island_tests)
  # It also times the atlas view against a frame; alone, so a parallel
  # run's load does not decide it.
  set_tests_properties(material.uv_islands PROPERTIES RUN_SERIAL TRUE)
  add_executable(dcc_uv_metrics_tests tests/test_uv_metrics.cpp)
  target_link_libraries(dcc_uv_metrics_tests PRIVATE dcc_core
    formwright_project_options formwright_project_warnings)
  add_test(NAME material.uv_metrics COMMAND dcc_uv_metrics_tests)
  add_executable(dcc_sculpt_session_tests tests/test_sculpt_session.cpp)
  target_link_libraries(dcc_sculpt_session_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.interactive_session COMMAND dcc_sculpt_session_tests)
  add_executable(dcc_voxel_sculpt_tests tests/test_voxel_sculpt.cpp)
  target_link_libraries(dcc_voxel_sculpt_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.sparse_voxel COMMAND dcc_voxel_sculpt_tests)
  add_executable(dcc_voxel_material_tests tests/test_voxel_material.cpp)
  target_link_libraries(dcc_voxel_material_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.voxel_material COMMAND dcc_voxel_material_tests)
  add_executable(dcc_detail_maps_tests tests/test_detail_maps.cpp)
  target_link_libraries(dcc_detail_maps_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.detail_maps COMMAND dcc_detail_maps_tests)
  add_executable(dcc_brush_material_tests tests/test_brush_materials.cpp)
  target_link_libraries(dcc_brush_material_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.brush_materials COMMAND dcc_brush_material_tests)
  add_executable(dcc_paint_pattern_tests tests/test_paint_pattern.cpp)
  target_link_libraries(dcc_paint_pattern_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.pattern COMMAND dcc_paint_pattern_tests)
  add_executable(dcc_texture_set_tests tests/test_texture_set.cpp)
  target_link_libraries(dcc_texture_set_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.texture_set COMMAND dcc_texture_set_tests)
  add_executable(dcc_voxel_smart_material_tests tests/test_voxel_smart_material.cpp)
  target_link_libraries(dcc_voxel_smart_material_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.voxel_smart_material COMMAND dcc_voxel_smart_material_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/resources/smart_materials)
  add_executable(dcc_brush_dynamics_tests tests/test_brush_dynamics.cpp)
  target_link_libraries(dcc_brush_dynamics_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.brush_dynamics COMMAND dcc_brush_dynamics_tests)
  add_executable(dcc_brush_image_tests tests/test_brush_image.cpp)
  target_link_libraries(dcc_brush_image_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.brush_image COMMAND dcc_brush_image_tests)
  add_executable(dcc_voxelize_tests tests/test_voxelize.cpp)
  target_link_libraries(dcc_voxelize_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.solid_voxelize COMMAND dcc_voxelize_tests)
  add_executable(dcc_sculpt_shapes_tests tests/test_sculpt_shapes.cpp)
  target_link_libraries(dcc_sculpt_shapes_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.shape_tools COMMAND dcc_sculpt_shapes_tests)
  add_executable(dcc_sculpt_frame_tests tests/test_sculpt_frame.cpp)
  target_link_libraries(dcc_sculpt_frame_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  target_compile_definitions(dcc_sculpt_frame_tests PRIVATE $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:FORMWRIGHT_OPTIMIZED_BUILD=1>)
  add_test(NAME sculpt.frame_budget COMMAND dcc_sculpt_frame_tests)
  set_tests_properties(sculpt.frame_budget PROPERTIES
    SKIP_RETURN_CODE 77 LABELS perf RUN_SERIAL TRUE)
  # Timings at sculpture scale; run by hand, not by ctest.
  add_executable(dcc_sculpt_tools_bench tests/bench_sculpt_tools.cpp)
  target_link_libraries(dcc_sculpt_tools_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_voxel_engine_bench tests/bench_voxel_engine.cpp)
  target_link_libraries(dcc_voxel_engine_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_voxel_paint_bench tests/bench_voxel_paint.cpp)
  target_link_libraries(dcc_voxel_paint_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_voxel_density_bench tests/bench_voxel_density.cpp)
  target_link_libraries(dcc_voxel_density_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_voxel_relief_bench tests/bench_voxel_relief.cpp)
  target_link_libraries(dcc_voxel_relief_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_uv_unwrap_bench tests/bench_uv_unwrap.cpp)
  target_link_libraries(dcc_uv_unwrap_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_mesh_decimate_bench tests/bench_mesh_decimate.cpp)
  target_link_libraries(dcc_mesh_decimate_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_surface_relief_tests tests/test_surface_relief.cpp)
  target_link_libraries(dcc_surface_relief_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.surface_relief COMMAND dcc_surface_relief_tests)
  add_executable(dcc_voxel_surface_paint_tests tests/test_voxel_surface_paint.cpp)
  target_link_libraries(dcc_voxel_surface_paint_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.surface_paint COMMAND dcc_voxel_surface_paint_tests)
  add_executable(dcc_paint_coverage_index_tests tests/test_paint_coverage_index.cpp)
  target_link_libraries(dcc_paint_coverage_index_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.coverage_index COMMAND dcc_paint_coverage_index_tests)
  add_executable(dcc_voxel_remesh_bench tests/bench_voxel_remesh.cpp)
  target_link_libraries(dcc_voxel_remesh_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  option(FORMWRIGHT_SCULPT_PROTOTYPES "Build isolated sculpt cache/worker experiments" OFF)
  if(FORMWRIGHT_SCULPT_PROTOTYPES)
    # Compile the volume with an experimental distance oracle. Its definitions
    # satisfy the static core library's references without pulling its volume
    # object; production targets retain the ordinary, probe-free object.
    add_executable(dcc_sculpt_pipeline_bench tests/bench_sculpt_pipeline.cpp src/voxel_sculpt.cpp)
    target_compile_definitions(dcc_sculpt_pipeline_bench PRIVATE FORMWRIGHT_SCULPT_PROBE=1)
    target_include_directories(dcc_sculpt_pipeline_bench PRIVATE src)
    target_link_libraries(dcc_sculpt_pipeline_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
    add_test(NAME sculpt.pipeline_prototype COMMAND dcc_sculpt_pipeline_bench)
    set_tests_properties(sculpt.pipeline_prototype PROPERTIES LABELS experimental RUN_SERIAL TRUE)
  endif()
  add_executable(dcc_sculpt_bench tests/bench_sculpt.cpp)
  target_include_directories(dcc_sculpt_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_sculpt_bench PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_sculpt_tuning tests/tune_sculpt.cpp)
  target_link_libraries(dcc_sculpt_tuning PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_executable(dcc_sculpt_tuning_tests tests/test_sculpt_tuning.cpp)
  target_link_libraries(dcc_sculpt_tuning_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.brush_tuning COMMAND dcc_sculpt_tuning_tests)
  function(add_surface_test target test_name source)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE dcc_core
      formwright_project_options formwright_project_warnings)
    add_test(NAME ${test_name} COMMAND ${target})
  endfunction()
  # The thread pool is internal to src/, so this one reaches in for its header.
  add_executable(dcc_parallel_for_tests tests/test_parallel_for.cpp)
  target_include_directories(dcc_parallel_for_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_parallel_for_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.thread_pool COMMAND dcc_parallel_for_tests)
  add_surface_test(dcc_surface_mesh_tests surface.mesh_topology
    tests/test_surface_mesh.cpp)
  add_surface_test(dcc_surface_brush_tests surface.brush_tuning
    tests/test_surface_brushes.cpp)
  add_surface_test(dcc_surface_session_tests surface.session
    tests/test_surface_session.cpp)
  add_surface_test(dcc_surface_pose_tests surface.pose
    tests/test_surface_pose.cpp)
  add_surface_test(dcc_sculpt_gesture_tests surface.gestures
    tests/test_sculpt_gesture.cpp)
  add_surface_test(dcc_surface_filter_tests surface.filters
    tests/test_surface_filter.cpp)
  add_surface_test(dcc_surface_automask_tests surface.auto_masking
    tests/test_surface_automask.cpp)
  add_surface_test(dcc_surface_symmetry_tests surface.symmetry
    tests/test_surface_symmetry.cpp)
  add_surface_test(dcc_surface_hand_tests surface.hand
    tests/test_surface_hand.cpp)
  add_surface_test(dcc_surface_regions_tests surface.regions
    tests/test_surface_regions.cpp)
  add_surface_test(dcc_surface_deform_tests surface.deform_brushes
    tests/test_surface_deform.cpp)
  add_surface_test(dcc_surface_dyntopo_tests surface.dynamic_topology
    tests/test_surface_dyntopo.cpp)
  add_surface_test(dcc_surface_frame_tests surface.frame_budget
    tests/test_surface_frame.cpp)
  target_compile_definitions(dcc_surface_frame_tests PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:FORMWRIGHT_OPTIMIZED_BUILD=1>)
  set_tests_properties(surface.frame_budget PROPERTIES
    SKIP_RETURN_CODE 77 LABELS perf RUN_SERIAL TRUE)
  # Timings across mesh sizes; run by hand, not by ctest.
  add_executable(dcc_surface_bench tests/bench_surface_sculpt.cpp)
  target_link_libraries(dcc_surface_bench PRIVATE dcc_core
    formwright_project_options formwright_project_warnings)
  add_executable(dcc_surface_tuning tests/tune_surface_sculpt.cpp)
  target_link_libraries(dcc_surface_tuning PRIVATE dcc_core
    formwright_project_options formwright_project_warnings)
  add_executable(dcc_voxel_sculpt_host_tests tests/test_voxel_sculpt_host.cpp)
  target_link_libraries(dcc_voxel_sculpt_host_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.host_bridge COMMAND dcc_voxel_sculpt_host_tests)
  add_executable(dcc_ibl_tests tests/test_ibl.cpp)
  target_link_libraries(dcc_ibl_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.image_based_lighting COMMAND dcc_ibl_tests)
  add_executable(dcc_realtime_render_tests tests/test_realtime_render.cpp)
  target_link_libraries(dcc_realtime_render_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.realtime_pbr COMMAND dcc_realtime_render_tests)
  add_executable(dcc_evaluation_graph_tests tests/test_evaluation_graph.cpp)
  target_link_libraries(dcc_evaluation_graph_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.evaluation_graph COMMAND dcc_evaluation_graph_tests)
  add_executable(dcc_headless_render_tests tests/test_headless_render.cpp)
  target_link_libraries(dcc_headless_render_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.headless COMMAND dcc_headless_render_tests)
  add_executable(dcc_headless_reference_tests tests/test_headless_reference.cpp)
  target_link_libraries(dcc_headless_reference_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.headless_reference COMMAND dcc_headless_reference_tests)
  add_test(NAME cli.deterministic_render COMMAND "${CMAKE_COMMAND}"
    -DFORMWRIGHT_CLI=$<TARGET_FILE:formwright_cli>
    -DFORMWRIGHT_WORK=${CMAKE_CURRENT_BINARY_DIR}/render_determinism
    -P ${CMAKE_CURRENT_SOURCE_DIR}/scripts/cli_render_determinism.cmake)
  add_executable(dcc_path_trace_tests tests/test_path_trace.cpp)
  target_include_directories(dcc_path_trace_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_path_trace_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.path_trace COMMAND dcc_path_trace_tests)

  add_executable(dcc_composite_tests tests/test_composite.cpp)
  target_include_directories(dcc_composite_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_composite_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.composite COMMAND dcc_composite_tests)


  add_executable(dcc_path_controls_tests tests/test_path_controls.cpp)
  target_include_directories(dcc_path_controls_tests PRIVATE src)
  target_link_libraries(dcc_path_controls_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.path_controls COMMAND dcc_path_controls_tests)
  add_executable(dcc_adaptive_sampling_tests tests/test_adaptive_sampling.cpp)
  target_link_libraries(dcc_adaptive_sampling_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.adaptive_sampling COMMAND dcc_adaptive_sampling_tests)
  add_executable(dcc_world_graph_tests tests/test_world_graph.cpp)
  target_link_libraries(dcc_world_graph_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.world_graph COMMAND dcc_world_graph_tests)

  add_executable(dcc_surface_graph_tests tests/test_surface_graph.cpp)
  target_link_libraries(dcc_surface_graph_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.surface_graph COMMAND dcc_surface_graph_tests)
# OIDN is optional and loads at runtime; its TBB uses RTLD_DEEPBIND, which
# the ASan runtime rejects, so sanitizer runs test the rest without it.
if(FORMWRIGHT_ENABLE_ASAN_UBSAN)
  set_tests_properties(render.path_trace PROPERTIES
    ENVIRONMENT "FORMWRIGHT_OIDN_LIBRARY=none")
endif()
  add_executable(dcc_blend_impasto_tests tests/test_blend_impasto.cpp)
  target_include_directories(dcc_blend_impasto_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_blend_impasto_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME io.blend_impasto COMMAND dcc_blend_impasto_tests)
  add_executable(dcc_environment_tests tests/test_environment.cpp)
  target_link_libraries(dcc_environment_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.environment COMMAND dcc_environment_tests)
  add_executable(dcc_blend_io_tests tests/test_blend_io.cpp)
  target_include_directories(dcc_blend_io_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(dcc_blend_io_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME io.blend COMMAND dcc_blend_io_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/blend)
  add_executable(dcc_brush_stroke_tests tests/test_brush_stroke.cpp)
  target_link_libraries(dcc_brush_stroke_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.brush_stroke COMMAND dcc_brush_stroke_tests)
  add_executable(dcc_paint_undo_tests tests/test_paint_undo.cpp)
  target_link_libraries(dcc_paint_undo_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.tile_undo COMMAND dcc_paint_undo_tests)
  add_executable(dcc_layer_filter_tests tests/test_layer_filter.cpp)
  target_link_libraries(dcc_layer_filter_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.layer_filter COMMAND dcc_layer_filter_tests)
  add_executable(dcc_fill_projection_tests tests/test_fill_projection.cpp)
  target_link_libraries(dcc_fill_projection_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.fill_projection COMMAND dcc_fill_projection_tests)
  add_executable(dcc_color_picker_tests tests/test_color_picker.cpp)
  target_link_libraries(dcc_color_picker_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.color_picker COMMAND dcc_color_picker_tests)

  add_executable(dcc_number_edit_tests tests/test_number_edit.cpp)
  target_link_libraries(dcc_number_edit_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME ui.number_edit COMMAND dcc_number_edit_tests)
  add_executable(dcc_rotation_tests tests/test_rotation.cpp)
  target_link_libraries(dcc_rotation_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME ui.rotation COMMAND dcc_rotation_tests)
  add_executable(dcc_paint_coverage_tests tests/test_paint_coverage.cpp)
  target_link_libraries(dcc_paint_coverage_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.dab_batch_coverage COMMAND dcc_paint_coverage_tests)
  add_executable(dcc_remesh_cost_tests tests/test_remesh_cost.cpp)
  target_link_libraries(dcc_remesh_cost_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME sculpt.remesh_cost COMMAND dcc_remesh_cost_tests)
  add_executable(dcc_paint_visibility_tests tests/test_paint_visibility.cpp)
  target_link_libraries(dcc_paint_visibility_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.front_surface_visibility COMMAND dcc_paint_visibility_tests)
  add_executable(dcc_gpu_paint_session_tests tests/test_gpu_paint_session.cpp)
  target_link_libraries(dcc_gpu_paint_session_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME paint.gpu_session_boundary COMMAND dcc_gpu_paint_session_tests)
  add_executable(dcc_gltf_io_tests tests/test_gltf_io.cpp)
  target_link_libraries(dcc_gltf_io_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  # The round-trip tests read exported files back with cgltf itself, whose
  # implementation dcc_core already compiles.
  target_include_directories(dcc_gltf_io_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf)
  add_test(NAME io.gltf_import COMMAND dcc_gltf_io_tests)
  add_executable(dcc_plane_cut_tests tests/test_plane_cut.cpp)
  target_link_libraries(dcc_plane_cut_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME mesh.plane_cut COMMAND dcc_plane_cut_tests)

  add_executable(dcc_mesh_edit_tests tests/test_mesh_edit.cpp)
  target_link_libraries(dcc_mesh_edit_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME mesh.component_edit COMMAND dcc_mesh_edit_tests)
  add_executable(dcc_outliner_ops_tests tests/test_outliner_ops.cpp)
  target_link_libraries(dcc_outliner_ops_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  target_compile_definitions(dcc_outliner_ops_tests PRIVATE FORMWRIGHT_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  add_test(NAME viewport.outliner_ops COMMAND dcc_outliner_ops_tests)
  add_executable(dcc_preview_io_tests tests/test_preview_io.cpp)
  target_link_libraries(dcc_preview_io_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME preview.scene_io COMMAND dcc_preview_io_tests)
  add_executable(dcc_render_output_tests tests/test_render_output.cpp)
  target_link_libraries(dcc_render_output_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.save_png COMMAND dcc_render_output_tests)
  add_executable(dcc_render_menu_tests tests/test_render_menu.cpp)
  target_link_libraries(dcc_render_menu_tests PRIVATE dcc_core formwright_project_options formwright_project_warnings)
  add_test(NAME render.settings_menu COMMAND dcc_render_menu_tests)
  if(TARGET dcc_opensubdiv)
    add_executable(dcc_opensubdiv_tests tests/test_opensubdiv.cpp)
    target_link_libraries(dcc_opensubdiv_tests PRIVATE dcc_opensubdiv
      formwright_project_options formwright_project_warnings)
    add_test(NAME mesh.opensubdiv COMMAND dcc_opensubdiv_tests)
  endif()
  add_test(NAME render.cli_world COMMAND "${CMAKE_COMMAND}"
    -DFORMWRIGHT_RENDER=$<TARGET_FILE:formwright_render>
    -DFORMWRIGHT_WORK=${CMAKE_CURRENT_BINARY_DIR}/render-world-test
    -P ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_render_world.cmake)
  add_test(NAME cli.apply_transaction COMMAND formwright_cli
    --command "CM,1,43756265;CO,2,1,0,43756265")
  set_tests_properties(cli.apply_transaction PROPERTIES
    PASS_REGULAR_EXPRESSION "\\\"ok\\\":true.*M 1 43756265.*O 2 1 0 43756265")
  add_test(NAME cli.report_validation_error COMMAND formwright_cli
    --command "CO,1,99,0,42726f6b656e")
  set_tests_properties(cli.report_validation_error PROPERTIES WILL_FAIL TRUE)
  add_test(NAME cli.material_render COMMAND formwright_cli
    --material ${CMAKE_CURRENT_SOURCE_DIR}/resources/materials/brick_wall.json
    --material-out ${CMAKE_CURRENT_BINARY_DIR}/material_render --material-size 32
    --material-preview)
  set_tests_properties(cli.material_render PROPERTIES
    PASS_REGULAR_EXPRESSION "base_color.png")
  add_test(NAME cli.protocol_capabilities COMMAND formwright_cli --request
    "{\"version\":1,\"method\":\"capabilities\"}")
  set_tests_properties(cli.protocol_capabilities PROPERTIES
    PASS_REGULAR_EXPRESSION "\"capabilities\".*\"scene.get\"")
endif()

find_package(Python 3.9 COMPONENTS Interpreter Development.Module REQUIRED)
# The Windows release stage is a source mirror with .git excluded, so it has
# no commit range to check. A normal checkout still runs the gate. CI turns it
# off: its style job checks the same rules, and the build jobs lack the tools.
option(FORMWRIGHT_LOCAL_STYLE "Check changed C++ files on every build" ON)
if(FORMWRIGHT_LOCAL_STYLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
  add_custom_target(formwright_local_style ALL
    COMMAND "${Python_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_style.py" --local
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Checking changed C++ files with local style rules"
    VERBATIM)
endif()
execute_process(
  COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
  OUTPUT_VARIABLE nanobind_ROOT
  OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY)
find_package(nanobind CONFIG REQUIRED)

nanobind_add_module(_andcc_buffers NB_SUPPRESS_WARNINGS src/python/buffer_module.cpp)
target_link_libraries(_andcc_buffers PRIVATE formwright_project_options formwright_project_warnings)
nanobind_add_module(_andcc_scene NB_SUPPRESS_WARNINGS src/python/scene_module.cpp)
target_link_libraries(_andcc_scene PRIVATE dcc_core formwright_project_options formwright_project_warnings)
nanobind_add_module(_andcc_material NB_SUPPRESS_WARNINGS src/python/material_module.cpp)
target_link_libraries(_andcc_material PRIVATE dcc_core formwright_project_options formwright_project_warnings)

# Recent MSVC STL headers call the UCRT invalid-parameter helpers from
# nanobind's static support library and extension targets.  Some Python/Windows include orders can
# cause corecrt.h to be seen before its CRT declarations are enabled, which
# then produces errors in xmemory/atomic such as "_invalid_parameter is not a
# member of the global namespace".  Make the declaration policy explicit for
# all nanobind targets (Windows/MSVC only).
if(MSVC)
  foreach(formwright_nanobind_target
      nanobind-static nanobind-staticd _andcc_buffers _andcc_scene _andcc_material)
    if(TARGET ${formwright_nanobind_target})
      target_compile_definitions(${formwright_nanobind_target} PRIVATE
        _CRT_FUNCTIONS_REQUIRED=1)
      target_compile_options(${formwright_nanobind_target} PRIVATE
        /FIcorecrt.h)
    endif()
  endforeach()
endif()

if(BUILD_TESTING AND NOT FORMWRIGHT_ENABLE_TSAN)
  nanobind_sanitizer_preload_env(FORMWRIGHT_SANITIZER_ENV _andcc_buffers)
  set(FORMWRIGHT_TEST_ENV "PYTHONPATH=$<TARGET_FILE_DIR:_andcc_buffers>" "${FORMWRIGHT_SANITIZER_ENV}")
  if(FORMWRIGHT_ENABLE_ASAN_UBSAN)
    # CPython and extension dependencies own process-global allocations; this
    # target uses ASan for invalid access and UBSan for undefined behavior.
    list(APPEND FORMWRIGHT_TEST_ENV "ASAN_OPTIONS=detect_leaks=0")
  endif()
  add_test(
    NAME python.owned_buffer_lifetime
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_owned_buffer.py")
  add_test(
    NAME python.transactional_scene
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scene_python.py")
  set_tests_properties(python.owned_buffer_lifetime PROPERTIES
    ENVIRONMENT "${FORMWRIGHT_TEST_ENV}")
  set_tests_properties(python.transactional_scene PROPERTIES
    ENVIRONMENT "${FORMWRIGHT_TEST_ENV}")
  add_test(
    NAME python.material_graph
    COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_material_python.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/resources/materials")
  set_tests_properties(python.material_graph PROPERTIES
    ENVIRONMENT "${FORMWRIGHT_TEST_ENV}")
endif()

if(BUILD_TESTING AND FORMWRIGHT_ENABLE_TSAN)
  message(STATUS "Python-hosted tests are skipped under TSan; native core tests remain enabled")
endif()

# Native tests use assert, sometimes around the operation under test. Keep
# those checks active in optimized builds as well as Debug.
if(BUILD_TESTING)
  get_property(formwright_directory_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(formwright_test_target IN LISTS formwright_directory_targets)
    if(formwright_test_target MATCHES "^dcc_.*_tests$")
      if(MSVC)
        target_compile_options(${formwright_test_target} PRIVATE /UNDEBUG)
      else()
        target_compile_options(${formwright_test_target} PRIVATE -UNDEBUG)
      endif()
    endif()
  endforeach()
endif()

# Keep the install layout usable by both local package managers and CPack.  The
# core library and headers are installed alongside the CLI so a release archive
# contains the same public API that a source build exposes.
install(TARGETS dcc_core formwright_cli formwright_render
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(TARGET formwright_viewport)
  install(TARGETS formwright_viewport
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY resources/fonts/ DESTINATION ${CMAKE_INSTALL_DATADIR}/formwright/fonts)
install(DIRECTORY resources/materials/ DESTINATION ${CMAKE_INSTALL_DATADIR}/formwright/materials)
install(DIRECTORY resources/smart_materials/ DESTINATION ${CMAKE_INSTALL_DATADIR}/formwright/smart_materials)
install(FILES resources/formwright_splash.png
  DESTINATION ${CMAKE_INSTALL_BINDIR})

set(CPACK_PACKAGE_NAME "formwright")
set(CPACK_PACKAGE_VENDOR "Formwright")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "C++23 digital content creation prototype")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_GENERATOR "TGZ")
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
include(CPack)
