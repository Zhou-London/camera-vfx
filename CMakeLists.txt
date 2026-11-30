cmake_minimum_required(VERSION 3.26)
project(CameraVFX LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(cameravfxBinDir "${PROJECT_BINARY_DIR}/$<CONFIG>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${cameravfxBinDir}")
if(MSVC)
  add_compile_options(/W3 /permissive- /utf-8 /MP)
endif()

set(CAMERAVFX_VFX_RUNTIME_DIR "${PROJECT_SOURCE_DIR}/third_party/nvvfx_runtime" CACHE PATH
    "NVIDIA Video Effects 1.3 runtime (NVVideoEffects.dll, nvVFX*.dll, nvngx_*.dll), copied next to CameraVFX.exe as nvvfx_runtime")

set(FTXUI_QUIET ON CACHE BOOL "" FORCE)
set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/ftxui EXCLUDE_FROM_ALL)

set(cameravfxDefinitions _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

# Modules, lowest first. A module sees only what it links:
#   util  logging, clocks, statistics
#   core  capture -> pacing -> present pipeline (src/core); no NVIDIA SDK, no terminal UI
#   vfx   Maxine frame generation / super resolution / TrueHDR, plugged into core as a FrameStage
#   ui    terminal dashboard over the telemetry model; knows neither core's pipeline nor vfx
#   gui   controls drawn over the picture (Direct2D in software); produces overlay frames, knows no pipeline
#   agent Claude Code as a child process (stream-json), preset prompts; knows no pipeline and no UI
#   app   options, settings and status: wires core + vfx + ui together
add_library(cameravfx_util STATIC
  src/core/util/common.cpp
)
target_include_directories(cameravfx_util PUBLIC src/core)
target_compile_definitions(cameravfx_util PUBLIC ${cameravfxDefinitions})

add_library(cameravfx_core STATIC
  src/core/audio/audio_monitor.cpp
  src/core/capture/frame_diff.cpp
  src/core/capture/frame_source.cpp
  src/core/capture/glitch_detector.cpp
  src/core/capture/mf_capture.cpp
  src/core/capture/synthetic_source.cpp
  src/core/capture/timecode.cpp
  src/core/gfx/blit.cpp
  src/core/gfx/color_convert.cpp
  src/core/gfx/device.cpp
  src/core/gfx/gpu_profiler.cpp
  src/core/gfx/png_dump.cpp
  src/core/pacing/cadence.cpp
  src/core/pacing/clocks.cpp
  src/core/pacing/lead.cpp
  src/core/pacing/multiplier.cpp
  src/core/pacing/pacer.cpp
  src/core/pipeline/pipeline.cpp
  src/core/present/present_monitor.cpp
  src/core/present/presenter.cpp
)
target_link_libraries(cameravfx_core PUBLIC
  cameravfx_util
  d3d11 dxgi d3dcompiler mfplat mf mfreadwrite mfuuid ole32 shlwapi windowscodecs winmm user32 avrt cfgmgr32)

add_library(cameravfx_vfx STATIC
  src/vfx/vfx_chain.cpp
  src/vfx/vfx_quality.cpp
  src/vfx/vfx_stage.cpp
  third_party/nvvfx/src/nvVideoEffectsProxy.cpp
  third_party/nvvfx/src/nvCVImageProxy.cpp
)
target_include_directories(cameravfx_vfx PUBLIC src PRIVATE third_party/nvvfx/include)
target_link_libraries(cameravfx_vfx PUBLIC cameravfx_core)

add_library(cameravfx_ui STATIC
  src/ui/dashboard.cpp
)
target_include_directories(cameravfx_ui PUBLIC src)
target_link_libraries(cameravfx_ui PUBLIC cameravfx_util PRIVATE ftxui::component ftxui::dom ftxui::screen)

add_library(cameravfx_gui STATIC
  src/gui/overlay_ui.cpp
)
target_include_directories(cameravfx_gui PUBLIC src)
target_link_libraries(cameravfx_gui PUBLIC cameravfx_util PRIVATE d2d1 dwrite windowscodecs ole32)

add_library(cameravfx_agent STATIC
  src/agent/claude_session.cpp
  src/agent/image_payload.cpp
  src/agent/json.cpp
  src/agent/presets.cpp
)
target_include_directories(cameravfx_agent PUBLIC src)
target_link_libraries(cameravfx_agent PUBLIC cameravfx_util PRIVATE windowscodecs ole32 oleaut32)

add_library(cameravfx_app STATIC
  src/app/app.cpp
  src/app/app_assist.cpp
  src/app/app_settings.cpp
  src/app/app_status.cpp
  src/app/config.cpp
  src/app/selftest.cpp
)
target_link_libraries(cameravfx_app PUBLIC cameravfx_core cameravfx_vfx cameravfx_ui cameravfx_gui cameravfx_agent)

add_executable(CameraVFX src/app/main.cpp)
target_link_libraries(CameraVFX PRIVATE cameravfx_app)

get_property(multiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
set(builtConfigs ${CMAKE_BUILD_TYPE})
if(multiConfig)
  set(builtConfigs ${CMAKE_CONFIGURATION_TYPES})
endif()
foreach(config IN LISTS builtConfigs)
  foreach(settingsFile CameraVFX.ini CameraVFX.prompts.txt)
    if(NOT EXISTS "${PROJECT_BINARY_DIR}/${config}/${settingsFile}")
      file(COPY "${PROJECT_SOURCE_DIR}/${settingsFile}" DESTINATION "${PROJECT_BINARY_DIR}/${config}")
    endif()
  endforeach()
endforeach()

file(GLOB_RECURSE vfxRuntimeFiles CONFIGURE_DEPENDS "${CAMERAVFX_VFX_RUNTIME_DIR}/*")
if(EXISTS "${CAMERAVFX_VFX_RUNTIME_DIR}/NVVideoEffects.dll")
  set(vfxRuntimeCopy "${cameravfxBinDir}/nvvfx_runtime")
  add_custom_command(
    OUTPUT "${vfxRuntimeCopy}/copied.stamp"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CAMERAVFX_VFX_RUNTIME_DIR}" "${vfxRuntimeCopy}"
    COMMAND ${CMAKE_COMMAND} -E touch "${vfxRuntimeCopy}/copied.stamp"
    DEPENDS ${vfxRuntimeFiles}
    COMMENT "Copying the VFX runtime next to CameraVFX.exe"
    VERBATIM)
  add_custom_target(vfx_runtime ALL DEPENDS "${vfxRuntimeCopy}/copied.stamp")
else()
  message(WARNING
    "NVIDIA VFX runtime not found in ${CAMERAVFX_VFX_RUNTIME_DIR}.\n"
    "CameraVFX builds, but frame generation, super resolution and TrueHDR cannot start and install fails.\n"
    "Fetch it with:  powershell -ExecutionPolicy Bypass -File tools/get-vfx-runtime.ps1\n"
    "or point -DCAMERAVFX_VFX_RUNTIME_DIR=<dir> at an existing copy; the next build picks it up.")
endif()

install(TARGETS CameraVFX RUNTIME DESTINATION .)
install(FILES CameraVFX.ini CameraVFX.prompts.txt DESTINATION .)
install(DIRECTORY "${CAMERAVFX_VFX_RUNTIME_DIR}/" DESTINATION nvvfx_runtime)

enable_testing()
foreach(test pacing_test startup_test repeat_test glitch_test)
  add_executable(${test} tests/${test}.cpp)
  target_link_libraries(${test} PRIVATE cameravfx_core)
  add_test(NAME ${test} COMMAND ${test})
endforeach()

add_executable(log_test tests/log_test.cpp)
target_link_libraries(log_test PRIVATE cameravfx_util)
add_test(NAME log_test COMMAND log_test)

foreach(tool audio_test pipeline_demo)
  add_executable(${tool} tests/${tool}.cpp)
  target_link_libraries(${tool} PRIVATE cameravfx_core)
endforeach()

add_executable(agent_test tests/agent_test.cpp)
target_link_libraries(agent_test PRIVATE cameravfx_agent)
add_test(NAME agent_test COMMAND agent_test)

add_executable(tui_demo tests/tui_demo.cpp)
target_link_libraries(tui_demo PRIVATE cameravfx_ui)
