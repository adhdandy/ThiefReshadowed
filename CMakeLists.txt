cmake_minimum_required(VERSION 3.24)
project(ThiefReshadowed VERSION 0.2.0 LANGUAGES C CXX)

# Thief: Deadly Shadows rebuilt from statically recompiled C.
#
# At configure time tools/recomp/thiefreshadowed.py lifts your copy of T3Main.exe to
# C (build/<cfg>/gen). Those sources are compiled together with:
#
#   src/core      portable runtime core: dispatch, guest address space,
#                 instruction helpers, DXT codec (any OS, 32/64-bit, x86/ARM)
#   src/platform  per-OS primitives (virtual memory)
#   src/common    logging (portable); INI helpers (Windows)
#   src/runtime   the interface between the generated C and its host
#   src/render    the engine's renderer in C++ and the native Vulkan backend
#   src/hle       the 64-bit Windows host: the game's imports as host
#                 functions over the guest address space (docs/HOST64.md)
#   src/host      the Direct3D 8 DLL over the Vulkan backend
#
# T3R_HOST selects the platform host:
#   hle          Windows x64: the playable ThiefReshadowed.exe. Android (64-bit): the
#                same host over the Win32 compatibility layer
#                (src/platform/win32), the app ThiefReshadowed.apk. Linux
#                (64-bit): the same in an SDL3 window (src/desktop,
#                cmake/DesktopApp.cmake), the program ThiefReshadowed. macOS
#                (Apple's compiler): as Linux, ThiefReshadowed.app. iOS
#                (Xcode): as macOS, ThiefReshadowed.ipa (cmake/IosApp.cmake).
#   none         any other target (x86, ARM64 Windows, macOS with Zig): the
#                game and the core are built and linked against the host
#                interface stubs (src/core/host_unported.cpp) into
#                t3r_portable_check, which tests what runs without a host.
#                On Android the same check is also the app, ThiefReshadowed.apk
#                (src/android, cmake/AndroidApk.cmake).
#                This is where a new platform host goes.
#                On 32-bit x86 Windows also the x87 self-tests.
# See CMakePresets.json for the x86 / x64 / ARM64 configurations.

# The target's OS. (WIN32 can stay set when cross-compiling from a Windows
# host, so the system name is what is tested.)
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(T3R_TARGET_WINDOWS TRUE)
else()
  set(T3R_TARGET_WINDOWS FALSE)
endif()

set(T3R_TARGET_LINUX FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(T3R_TARGET_LINUX TRUE)
endif()
# macOS: SDL's window and sound need Apple's system headers, which Zig has not.
set(T3R_TARGET_MACOS FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
  set(T3R_TARGET_MACOS TRUE)
endif()
set(T3R_TARGET_IOS FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(T3R_TARGET_IOS TRUE)
  add_compile_definitions(T3R_IOS)
endif()
if((T3R_TARGET_WINDOWS AND MSVC OR ANDROID OR T3R_TARGET_LINUX OR T3R_TARGET_MACOS OR T3R_TARGET_IOS) AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(_t3r_default_host hle)
else()
  set(_t3r_default_host none)
endif()
# Android builds made when the app was only the self-check cached "none".
if(ANDROID AND NOT DEFINED CACHE{T3R_ANDROID_GAME_HOST})
  unset(T3R_HOST CACHE)
  set(T3R_ANDROID_GAME_HOST ON CACHE INTERNAL "")
endif()
# And Linux builds from when there was no program for it.
if(T3R_TARGET_LINUX AND NOT DEFINED CACHE{T3R_LINUX_GAME_HOST})
  unset(T3R_HOST CACHE)
  set(T3R_LINUX_GAME_HOST ON CACHE INTERNAL "")
endif()
set(T3R_HOST "${_t3r_default_host}" CACHE STRING "Platform host: hle (64-bit Windows, Linux, macOS, iOS or Android) or none")
set_property(CACHE T3R_HOST PROPERTY STRINGS hle none)
if(T3R_HOST STREQUAL "hle" AND NOT ((T3R_TARGET_WINDOWS OR ANDROID OR T3R_TARGET_LINUX OR T3R_TARGET_MACOS OR T3R_TARGET_IOS) AND CMAKE_SIZEOF_VOID_P EQUAL 8))
  message(FATAL_ERROR "The hle host is 64-bit Windows, Linux, macOS (with Apple's compiler), iOS or Android.")
endif()
if(NOT T3R_HOST MATCHES "^(hle|none)$")
  message(FATAL_ERROR "T3R_HOST is hle or none (the 32-bit passthrough host is gone; build x64).")
endif()
message(STATUS "ThiefReshadowed host: ${T3R_HOST} (${CMAKE_SYSTEM_NAME}, ${CMAKE_SYSTEM_PROCESSOR}, ${CMAKE_SIZEOF_VOID_P}-byte pointers)")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(T3R_GAME_DIR "" CACHE PATH "Thief: Deadly Shadows install folder (contains System\\T3Main.exe)")
set(T3R_DIST_DIR "${CMAKE_BINARY_DIR}/dist")
set(T3R_GEN_DIR "${CMAKE_BINARY_DIR}/gen")

find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)

# --- Recompile T3Main.exe -------------------------------------------------
set(T3R_GAME_EXE "${T3R_GAME_DIR}/System/T3Main.exe")
if(NOT EXISTS "${T3R_GAME_EXE}")
  message(FATAL_ERROR "T3Main.exe not found at '${T3R_GAME_EXE}'. Configure with -DT3R_GAME_DIR=<Thief folder>.")
endif()
set(T3R_RECOMP_INPUTS
  "${CMAKE_SOURCE_DIR}/tools/recomp/thiefreshadowed.py"
  "${CMAKE_SOURCE_DIR}/config/recomp.toml"
  "${T3R_GAME_EXE}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${T3R_RECOMP_INPUTS})

set(_stamp "${T3R_GEN_DIR}/sources.txt")
set(_stale TRUE)
if(EXISTS "${_stamp}")
  set(_stale FALSE)
  foreach(in IN LISTS T3R_RECOMP_INPUTS)
    if("${in}" IS_NEWER_THAN "${_stamp}")
      set(_stale TRUE)
    endif()
  endforeach()
endif()
if(_stale)
  message(STATUS "Recompiling T3Main.exe -> ${T3R_GEN_DIR} (about a minute)")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" -P "${CMAKE_SOURCE_DIR}/tools/recomp/thiefreshadowed.py"
            "${T3R_GAME_EXE}" -o "${T3R_GEN_DIR}" --config "${CMAKE_SOURCE_DIR}/config/recomp.toml"
    RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "Recompiler failed (${_rc})")
  endif()
  # The recompiler leaves unchanged files alone, the stamp among them: it is
  # dated here, or every configure after an edit of its inputs would run it again.
  file(TOUCH "${_stamp}")
endif()
file(STRINGS "${_stamp}" T3R_GEN_FILES)
list(TRANSFORM T3R_GEN_FILES PREPEND "${T3R_GEN_DIR}/")

# --- Compiler settings --------------------------------------------------------
# Generated code: optimised, no warnings (unreferenced labels etc.). Signed
# arithmetic wraps as on x86, and no multiply-add fusing, which would change
# the x87 results the game was built around.
if(MSVC)
  set(T3R_GEN_OPTIONS /W0 /bigobj /O2 /Gy)
  set(T3R_WARNINGS /W4 /permissive- /utf-8 /wd4100)
else()
  set(T3R_GEN_OPTIONS -w -O2 -fwrapv -fno-strict-aliasing -ffp-contract=off)
  set(T3R_WARNINGS -Wall -Wextra -Wno-unused-parameter)
endif()
if(T3R_TARGET_WINDOWS)
  add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
endif()
find_package(Threads REQUIRED)

# --- Portable targets ------------------------------------------------------------
add_library(t3r_game STATIC ${T3R_GEN_FILES})
target_include_directories(t3r_game PUBLIC src "${T3R_GEN_DIR}")
target_compile_options(t3r_game PRIVATE ${T3R_GEN_OPTIONS})

if(T3R_TARGET_WINDOWS)
  set(T3R_PLATFORM_SOURCES src/platform/memory_win32.cpp)
else()
  set(T3R_PLATFORM_SOURCES src/platform/memory_posix.cpp)
endif()
add_library(t3r_core STATIC
  src/common/log.cpp
  src/core/bink.cpp
  src/core/cpu.cpp
  src/core/culling.cpp
  src/core/dispatch.cpp
  src/core/dxt.cpp
  src/core/guest_memory.cpp
  src/core/normal_maps.cpp
  src/core/parallel.cpp
  src/render/flesh/draw.cpp
  src/render/flesh/material.cpp
  src/render/flesh/presets.cpp
  src/render/flesh/shadows.cpp
  src/render/flesh/state_cache.cpp
  src/render/flesh/textures.cpp
  src/render/flesh/view.cpp
  src/render/flesh/calls.cpp
  src/render/overlay.cpp
  ${T3R_PLATFORM_SOURCES})
target_include_directories(t3r_core PUBLIC src "${T3R_GEN_DIR}")
target_compile_options(t3r_core PRIVATE ${T3R_WARNINGS})
if(NOT MSVC)
  target_compile_options(t3r_core PRIVATE -fwrapv -ffp-contract=off)
endif()
target_link_libraries(t3r_core PUBLIC Threads::Threads)
if(ANDROID)
  target_link_libraries(t3r_core PUBLIC log)
endif()

# The Vulkan backend's portable parts (milestone 3 of docs/RENDERER_REWRITE.md),
# and the shader translator's check over a shader dump.
include(cmake/VulkanHeaders.cmake)
add_library(t3r_render_vk STATIC
  src/render/vulkan/context.cpp
  src/render/vulkan/sm1.cpp
  src/render/vulkan/fixed.cpp
  src/render/vulkan/resources.cpp
  src/render/vulkan/present.cpp
  src/render/vulkan/taa.cpp
  src/render/vulkan/tracker.cpp
  src/render/vulkan/vk.cpp)
target_include_directories(t3r_render_vk PUBLIC src)
target_compile_options(t3r_render_vk PRIVATE ${T3R_WARNINGS})
target_link_libraries(t3r_render_vk PUBLIC t3r_vulkan_headers t3r_core)  # t3r_core: the DXT codec
if(NOT T3R_TARGET_WINDOWS)
  target_link_libraries(t3r_render_vk PUBLIC ${CMAKE_DL_LIBS})
endif()
# Vulkan structs are initialised as {VK_STRUCTURE_TYPE_...}, the rest zero.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(T3R_VK_WARNINGS -Wno-missing-field-initializers)
endif()
target_compile_options(t3r_render_vk PRIVATE ${T3R_VK_WARNINGS})
if(NOT T3R_TARGET_IOS)  # no programs but the app there
  add_executable(t3r_sm1_check src/render/vulkan/sm1_check.cpp)
  target_compile_options(t3r_sm1_check PRIVATE ${T3R_WARNINGS})
  target_link_libraries(t3r_sm1_check PRIVATE t3r_render_vk)
endif()
if(T3R_TARGET_WINDOWS)  # not WIN32: it stays set when cross-compiling from Windows (Android)
  # The executor's base and the translator end to end (see the file).
  add_executable(t3r_vk_smoke src/render/vulkan/vk_smoke.cpp)
  target_compile_options(t3r_vk_smoke PRIVATE ${T3R_WARNINGS} ${T3R_VK_WARNINGS})
  target_link_libraries(t3r_vk_smoke PRIVATE t3r_render_vk user32)
  # The state tracker driven with Direct3D 8-style calls (see the file).
  add_executable(t3r_vk_tracker_test src/render/vulkan/tracker_test.cpp)
  target_compile_options(t3r_vk_tracker_test PRIVATE ${T3R_WARNINGS} ${T3R_VK_WARNINGS})
  target_link_libraries(t3r_vk_tracker_test PRIVATE t3r_render_vk user32)
endif()

# The game and the core against the host interface stubs (see T3R_HOST).
if(NOT T3R_TARGET_IOS)
  add_executable(t3r_portable_check src/core/portable_check.cpp src/core/self_check.cpp src/core/host_unported.cpp)
  target_compile_options(t3r_portable_check PRIVATE ${T3R_WARNINGS})
  target_link_libraries(t3r_portable_check PRIVATE t3r_game t3r_core)
endif()

# The native Vulkan backend (docs/RENDERER_REWRITE.md, milestone 3): the
# game's Direct3D 8 as vulkan\d3d8.dll. The host forwards the guest's
# Direct3D 8 objects to it.
function(t3r_add_d3d8_backend)
  add_library(t3r_d3d8 SHARED src/host/d3d8_vulkan.cpp src/host/d3d8_vulkan.def)
  target_compile_options(t3r_d3d8 PRIVATE ${T3R_WARNINGS} ${T3R_VK_WARNINGS})
  target_link_libraries(t3r_d3d8 PRIVATE t3r_render_vk user32)
  set_target_properties(t3r_d3d8 PROPERTIES
    OUTPUT_NAME d3d8
    RUNTIME_OUTPUT_DIRECTORY "${T3R_DIST_DIR}/vulkan"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${T3R_DIST_DIR}/vulkan"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${T3R_DIST_DIR}/vulkan"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${T3R_DIST_DIR}/vulkan")
  add_dependencies(ThiefReshadowed t3r_d3d8)
  # DXVK's Direct3D 9, left from builds that shipped DXVK: nothing loads it.
  file(REMOVE "${T3R_DIST_DIR}/vulkan/d3d9.dll")
endfunction()

# --- 64-bit host (docs/HOST64.md) -----------------------------------------------
# The imports implemented as host functions over the guest address space.
set(T3R_HLE_SOURCES
  src/hle/main.cpp
  src/hle/imports.cpp
  src/hle/memory.cpp
  src/hle/thread.cpp
  src/hle/kernel32.cpp
  src/hle/advapi32.cpp
  src/hle/hooks.cpp
  src/hle/user32.cpp
  src/hle/misc.cpp
  src/hle/com.cpp
  src/hle/dsound.cpp
  src/hle/d3d8.cpp
  src/hle/dinput.cpp
  src/hle/bink.cpp
  src/hle/mods.cpp
  src/hle/menus.cpp
  src/hle/camera.cpp
  src/hle/options.cpp
  src/hle/gamepad.cpp
  src/hle/joystick.cpp
  src/common/config.cpp
  src/core/host_unported.cpp)
if(T3R_HOST STREQUAL "hle" AND T3R_TARGET_WINDOWS)
  include(cmake/SDL3.cmake)
  add_executable(ThiefReshadowed WIN32 ${T3R_HLE_SOURCES})
  target_compile_definitions(ThiefReshadowed PRIVATE T3R_HLE)
  target_compile_options(ThiefReshadowed PRIVATE ${T3R_WARNINGS})
  target_link_libraries(ThiefReshadowed PRIVATE t3r_game t3r_core SDL3::SDL3-static user32 gdi32 shell32 advapi32 winmm version
                        imm32 ole32 dxguid dinput8)
  set_target_properties(ThiefReshadowed PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${T3R_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${T3R_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${T3R_DIST_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${T3R_DIST_DIR}")
  file(MAKE_DIRECTORY "${T3R_DIST_DIR}/vulkan" "${T3R_DIST_DIR}/openal")
  file(TO_NATIVE_PATH "${T3R_GAME_DIR}" T3R_GAME_DIR_NATIVE)
  configure_file(config/t3r.ini.in "${T3R_DIST_DIR}/t3r.ini.default" @ONLY)
  if(NOT EXISTS "${T3R_DIST_DIR}/t3r.ini")
    configure_file(config/t3r.ini.in "${T3R_DIST_DIR}/t3r.ini" @ONLY)
  endif()
  include(cmake/Backends.cmake)  # 64-bit DSOAL
  t3r_add_d3d8_backend()
endif()

if(T3R_HOST STREQUAL "hle" AND (T3R_TARGET_LINUX OR T3R_TARGET_MACOS OR T3R_TARGET_IOS))
  include(cmake/DesktopApp.cmake)
endif()

# The Android app: the game (T3R_HOST hle) or the self-check in a
# NativeActivity, packaged into an APK.
if(ANDROID)
  include(cmake/AndroidApk.cmake)
endif()

# --- Tests ----------------------------------------------------------------------
# x87 differential test: every x87 register-form instruction on the real FPU
# vs. the C the recompiler emits for it (tools/recomp/tests/x87_diff.py).
option(T3R_BUILD_TESTS "Build the recompiler self-tests (run with ctest)" ON)
if(T3R_BUILD_TESTS AND NOT T3R_TARGET_IOS)
  enable_testing()
  add_test(NAME portable_check COMMAND t3r_portable_check)
endif()
# The x87 test runs the real FPU through inline assembly: 32-bit x86 MSVC only.
if(T3R_BUILD_TESTS AND T3R_TARGET_WINDOWS AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(T3R_X87_DIFF_C "${CMAKE_BINARY_DIR}/tests/x87_diff.c")
  add_custom_command(
    OUTPUT "${T3R_X87_DIFF_C}"
    COMMAND "${Python3_EXECUTABLE}" -P "${CMAKE_SOURCE_DIR}/tools/recomp/tests/x87_diff.py" "${T3R_X87_DIFF_C}"
    DEPENDS "${CMAKE_SOURCE_DIR}/tools/recomp/tests/x87_diff.py" "${CMAKE_SOURCE_DIR}/tools/recomp/thiefreshadowed.py"
    COMMENT "Generating the x87 differential test")
  add_executable(t3r_x87_diff "${T3R_X87_DIFF_C}")
  target_include_directories(t3r_x87_diff PRIVATE src)
  target_link_libraries(t3r_x87_diff PRIVATE t3r_core)  # t3r_fsqrt
  target_compile_options(t3r_x87_diff PRIVATE /W0 /Od)
  add_test(NAME x87_diff COMMAND t3r_x87_diff)
  # The x87 cache across labels: random functions with loops and branches,
  # lifted with and without it (tools/recomp/tests/x87_flow.py).
  set(T3R_X87_FLOW_C "${CMAKE_BINARY_DIR}/tests/x87_flow.c")
  add_custom_command(
    OUTPUT "${T3R_X87_FLOW_C}"
    COMMAND "${Python3_EXECUTABLE}" -P "${CMAKE_SOURCE_DIR}/tools/recomp/tests/x87_flow.py" "${T3R_X87_FLOW_C}"
    DEPENDS "${CMAKE_SOURCE_DIR}/tools/recomp/tests/x87_flow.py" "${CMAKE_SOURCE_DIR}/tools/recomp/thiefreshadowed.py"
    COMMENT "Generating the x87 flow test")
  add_executable(t3r_x87_flow "${T3R_X87_FLOW_C}")
  target_include_directories(t3r_x87_flow PRIVATE src)
  target_link_libraries(t3r_x87_flow PRIVATE t3r_core)
  target_compile_options(t3r_x87_flow PRIVATE /W0)
  add_test(NAME x87_flow COMMAND t3r_x87_flow)
endif()
