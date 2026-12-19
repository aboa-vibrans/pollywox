# Native Linux builds of Pollywox: the VST2 plugin with its photoreal editor,
# a standalone test host and an offscreen UI snapshot tool.
# The MPC / Force builds are made by the SDK's tools/build.py (see Makefile).
cmake_minimum_required(VERSION 3.16)
project(pollywox_native CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../mpc-plugin-builder-sdk" CACHE PATH "MPC plugin builder SDK")
set(OUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/linux" CACHE PATH "Where the native outputs go")
if(NOT EXISTS "${SDK_DIR}/framework/mpc_plugin.h")
  message(FATAL_ERROR "MPC SDK not found at ${SDK_DIR} (set -DSDK_DIR=...)")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo cairo-xlib)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)

set(WARN -Wall -Wextra -Wno-unused-parameter)

add_library(pollywox_ui STATIC native/editor/ui_view.cpp)
target_include_directories(pollywox_ui PUBLIC native/editor)
target_link_libraries(pollywox_ui PUBLIC PkgConfig::CAIRO)
set_target_properties(pollywox_ui PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
target_compile_options(pollywox_ui PRIVATE ${WARN})

# The plugin: the unchanged MPC source with its entry point renamed, plus the editor wrapper.
add_library(pollywox_vst MODULE src/Pollywox.cpp native/editor/vst_editor.cpp)
set_source_files_properties(src/Pollywox.cpp PROPERTIES COMPILE_DEFINITIONS "VSTPluginMain=PollywoxCoreMain")
target_include_directories(pollywox_vst PRIVATE "${SDK_DIR}/framework" src native/editor)
target_link_libraries(pollywox_vst PRIVATE pollywox_ui PkgConfig::X11 PkgConfig::CAIRO pthread dl)
target_compile_options(pollywox_vst PRIVATE ${WARN})
target_link_options(pollywox_vst PRIVATE "-Wl,--version-script=${SDK_DIR}/tools/exports.map" -Wl,--no-undefined)
set_target_properties(pollywox_vst PROPERTIES
  OUTPUT_NAME pollywox PREFIX ""
  CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
  LIBRARY_OUTPUT_DIRECTORY "${OUT_DIR}/vst/Pollywox")

add_executable(pollywox-host native/host/host.cpp)
target_include_directories(pollywox-host PRIVATE "${SDK_DIR}/framework")
target_link_libraries(pollywox-host PRIVATE PkgConfig::X11 PkgConfig::CAIRO PkgConfig::SDL2 PkgConfig::ALSA pthread dl)
target_compile_options(pollywox-host PRIVATE ${WARN})
set_target_properties(pollywox-host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${OUT_DIR}")

add_executable(pollywox-snapshot native/tools/snapshot.cpp)
target_include_directories(pollywox-snapshot PRIVATE "${SDK_DIR}/framework")
target_link_libraries(pollywox-snapshot PRIVATE pollywox_ui dl)
target_compile_options(pollywox-snapshot PRIVATE ${WARN})
set_target_properties(pollywox-snapshot PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${OUT_DIR}")

add_executable(pollywox-render native/tools/render.cpp)
target_include_directories(pollywox-render PRIVATE "${SDK_DIR}/framework")
target_link_libraries(pollywox-render PRIVATE dl)
target_compile_options(pollywox-render PRIVATE ${WARN})
set_target_properties(pollywox-render PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${OUT_DIR}")
