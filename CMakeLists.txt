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

option(CAMERAVFX_VFX "NVIDIA Maxine frame generation, super resolution and TrueHDR" ON)
option(CAMERAVFX_TUI "Terminal dashboard (telemetry, settings popup)" ON)
option(CAMERAVFX_OVERLAY "Controls drawn over the picture, region screenshots" ON)
option(CAMERAVFX_AGENT "AI agent (Claude Code / Antigravity) answers for screenshots (needs CAMERAVFX_OVERLAY)" ON)
if(CAMERAVFX_AGENT AND NOT CAMERAVFX_OVERLAY)
  message(STATUS "CAMERAVFX_AGENT needs CAMERAVFX_OVERLAY: building without the agent")
  set(CAMERAVFX_AGENT OFF)
endif()
option(CAMERAVFX_OCR "Read screenshots with the OXR service and give the agent the text instead of the picture (needs CAMERAVFX_AGENT)" OFF)
if(CAMERAVFX_OCR AND NOT CAMERAVFX_AGENT)
  message(STATUS "CAMERAVFX_OCR needs CAMERAVFX_AGENT: building without OCR")
  set(CAMERAVFX_OCR OFF)
endif()

set(cameravfxDefinitions _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    CAMERAVFX_VFX=$<BOOL:${CAMERAVFX_VFX}> CAMERAVFX_TUI=$<BOOL:${CAMERAVFX_TUI}> CAMERAVFX_OVERLAY=$<BOOL:${CAMERAVFX_OVERLAY}> CAMERAVFX_AGENT=$<BOOL:${CAMERAVFX_AGENT}>
    CAMERAVFX_OCR=$<BOOL:${CAMERAVFX_OCR}>)

# Modules, lowest first. A module sees only what it links:
#   util  logging, clocks, statistics
#   core  capture -> pacing -> present pipeline (src/core); no NVIDIA SDK, no terminal UI
#   vfx   Maxine frame generation / super resolution / TrueHDR, plugged into core as a FrameStage
#   model status, settings and per-frame samples as plain data (header only): what every front end shows and sends
#   ui    terminal dashboard over the model; knows neither core's pipeline nor vfx
#   gui   controls drawn over the picture (Direct2D in software); produces overlay frames, knows no pipeline
#   agent AI CLI (Claude Code / Antigravity) as a child process (stream-json), preset prompts and message templates; knows no pipeline and no UI
#   ocr   screenshot -> Markdown through the OXR service: its HTTP client (httplib, nlohmann json) and the part
#         that saves the text and watches the service; knows no pipeline, no UI, no agent
# gui and agent are optional (CAMERAVFX_OVERLAY, CAMERAVFX_AGENT): switched off, they are not built and core
# compiles without the overlay texture, the mouse events and the frozen-frame screenshot.
# ocr is optional and off by default (CAMERAVFX_OCR, the office preset turns it on): switched off, it is not
# built and Claude gets the screenshot itself.
# ui is optional (CAMERAVFX_TUI): switched off, FTXUI is not built and the program logs plain lines.
# vfx is optional too (CAMERAVFX_VFX): switched off, only its table of quality names is built, VfxStage is an
# inert stand-in and the NVIDIA runtime is neither copied nor installed.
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
  src/vfx/vfx_quality.cpp
)
target_include_directories(cameravfx_vfx PUBLIC src)
target_link_libraries(cameravfx_vfx PUBLIC cameravfx_core)
if(CAMERAVFX_VFX)
  target_sources(cameravfx_vfx PRIVATE
    src/vfx/vfx_chain.cpp
    src/vfx/vfx_stage.cpp
    third_party/nvvfx/src/nvVideoEffectsProxy.cpp
    third_party/nvvfx/src/nvCVImageProxy.cpp
  )
  target_include_directories(cameravfx_vfx PRIVATE third_party/nvvfx/include)
endif()

add_library(cameravfx_model INTERFACE)
target_include_directories(cameravfx_model INTERFACE src)
target_link_libraries(cameravfx_model INTERFACE cameravfx_util)

add_library(cameravfx_app STATIC
  src/app/app.cpp
  src/app/app_settings.cpp
  src/app/app_status.cpp
  src/app/config.cpp
  src/app/selftest.cpp
)
target_link_libraries(cameravfx_app PUBLIC cameravfx_core cameravfx_vfx cameravfx_model)

if(CAMERAVFX_TUI)
  add_subdirectory(third_party/ftxui EXCLUDE_FROM_ALL)
  add_library(cameravfx_ui STATIC
    src/ui/dashboard.cpp
  )
  target_link_libraries(cameravfx_ui PUBLIC cameravfx_model PRIVATE ftxui::component ftxui::dom ftxui::screen)
  target_link_libraries(cameravfx_app PUBLIC cameravfx_ui)
endif()

if(CAMERAVFX_OVERLAY)
  add_library(cameravfx_gui STATIC
    src/gui/gamepad.cpp
    src/gui/markdown.cpp
    src/gui/overlay_ui.cpp
  )
  target_include_directories(cameravfx_gui PUBLIC src)
  target_link_libraries(cameravfx_gui PUBLIC cameravfx_util PRIVATE d2d1 dwrite windowscodecs ole32 xinput)
  target_sources(cameravfx_app PRIVATE src/app/app_assist.cpp)
  target_link_libraries(cameravfx_app PUBLIC cameravfx_gui)
endif()

if(CAMERAVFX_AGENT)
  add_library(cameravfx_agent STATIC
    src/agent/agent_session.cpp
    src/agent/json.cpp
    src/agent/presets.cpp
  )
  target_include_directories(cameravfx_agent PUBLIC src)
  target_link_libraries(cameravfx_agent PUBLIC cameravfx_util)
  target_link_libraries(cameravfx_app PUBLIC cameravfx_agent)
endif()

if(CAMERAVFX_OCR)
  add_library(cameravfx_ocr STATIC
    src/ocr/client.cpp
    src/ocr/ocr_service.cpp
    src/ocr/response_parser.cpp
  )
  target_include_directories(cameravfx_ocr PUBLIC src)
  target_include_directories(cameravfx_ocr SYSTEM PRIVATE third_party)
  target_compile_options(cameravfx_ocr PRIVATE /bigobj)
  target_link_libraries(cameravfx_ocr PUBLIC cameravfx_util PRIVATE ws2_32)
  target_link_libraries(cameravfx_app PUBLIC cameravfx_ocr)
endif()

add_executable(CameraVFX src/app/main.cpp)
target_link_libraries(CameraVFX PRIVATE cameravfx_app)

get_property(multiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
set(builtConfigs ${CMAKE_BUILD_TYPE})
if(multiConfig)
  set(builtConfigs ${CMAKE_CONFIGURATION_TYPES})
endif()
foreach(config IN LISTS builtConfigs)
  if(NOT EXISTS "${PROJECT_BINARY_DIR}/${config}/CameraVFX.ini")
    file(COPY "${PROJECT_SOURCE_DIR}/CameraVFX.ini" DESTINATION "${PROJECT_BINARY_DIR}/${config}")
  endif()
  # The prompts next to the exe are the user's to edit: a file is copied only where there is none of that name.
  if(CAMERAVFX_AGENT)
    file(GLOB promptFiles "${PROJECT_SOURCE_DIR}/prompts/*")
    foreach(promptFile IN LISTS promptFiles)
      cmake_path(GET promptFile FILENAME promptName)
      if(NOT EXISTS "${PROJECT_BINARY_DIR}/${config}/prompts/${promptName}")
        file(COPY "${promptFile}" DESTINATION "${PROJECT_BINARY_DIR}/${config}/prompts")
      endif()
    endforeach()
  endif()
endforeach()

file(GLOB_RECURSE vfxRuntimeFiles CONFIGURE_DEPENDS "${CAMERAVFX_VFX_RUNTIME_DIR}/*")
if(NOT CAMERAVFX_VFX)
elseif(EXISTS "${CAMERAVFX_VFX_RUNTIME_DIR}/NVVideoEffects.dll")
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
install(FILES CameraVFX.ini DESTINATION .)
if(CAMERAVFX_AGENT)
  install(DIRECTORY prompts/ DESTINATION prompts)
endif()
if(CAMERAVFX_VFX)
  install(DIRECTORY "${CAMERAVFX_VFX_RUNTIME_DIR}/" DESTINATION nvvfx_runtime)
endif()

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

if(CAMERAVFX_OVERLAY)
  foreach(test markdown_test overlay_test)
    add_executable(${test} tests/${test}.cpp)
    target_link_libraries(${test} PRIVATE cameravfx_gui)
    add_test(NAME ${test} COMMAND ${test})
  endforeach()
  add_executable(overlay_demo tests/overlay_demo.cpp)
  target_link_libraries(overlay_demo PRIVATE cameravfx_gui windowscodecs ole32)
endif()

if(CAMERAVFX_AGENT)
  add_executable(agent_test tests/agent_test.cpp)
  target_link_libraries(agent_test PRIVATE cameravfx_agent)
  add_test(NAME agent_test COMMAND agent_test)
endif()

if(CAMERAVFX_OCR)
  add_executable(ocr_test tests/ocr_test.cpp)
  target_link_libraries(ocr_test PRIVATE cameravfx_ocr)
  add_test(NAME ocr_test COMMAND ocr_test)
  # The client against an in-process stand-in for the service, which is an httplib server.
  add_executable(ocr_client_test tests/ocr_client_test.cpp)
  target_include_directories(ocr_client_test SYSTEM PRIVATE third_party)
  target_compile_options(ocr_client_test PRIVATE /bigobj)
  target_link_libraries(ocr_client_test PRIVATE cameravfx_ocr ws2_32)
  add_test(NAME ocr_client_test COMMAND ocr_client_test)
  add_executable(ocr_cli tests/ocr_cli.cpp)
  target_link_libraries(ocr_cli PRIVATE cameravfx_ocr)
endif()

if(CAMERAVFX_TUI)
  add_executable(tui_demo tests/tui_demo.cpp)
  target_link_libraries(tui_demo PRIVATE cameravfx_ui)
endif()
