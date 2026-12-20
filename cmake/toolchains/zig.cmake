# Toolchain: Zig as the C/C++ compiler (Clang inside), for the cross-platform
# builds (the CMakePresets "zig-*" presets):
#   cmake --preset zig-windows-x64
#   cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/zig.cmake -DT3R_ZIG_TARGET=<target>
#
# T3R_ZIG_TARGET is a Zig target: x86_64-windows-gnu, x86_64-linux-gnu.2.28,
# aarch64-linux-gnu.2.28, aarch64-macos, ... (default: this machine). Zig
# brings the C and C++ libraries of its targets, so any host builds any of
# them. Android is not one of them: it uses the NDK (android.cmake).
#
# Zig itself (ZIG_EXE, or else the pinned release below, ~50-95 MB) is
# downloaded once into build/toolchains, as the Zig project asks of
# automated downloads (https://ziglang.org/download/community-mirrors/):
# from the community mirrors in random order, with ziglang.org last. The
# mirror list is re-read from ziglang.org once a day; zig-mirrors.txt here is
# the fallback when that fails. Mirrors are untrusted: the archive must match
# the SHA-256 in ziglang.org's release index, pinned below (in place of the
# minisign check, it accepts those exact bytes and nothing else).

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/FetchToolchain.cmake")
set(CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ZIG_EXE T3R_ZIG_TARGET T3R_TOOLCHAINS_DIR)

set(T3R_ZIG_VERSION 0.17.1)
# From https://ziglang.org/download/index.json
set(_zig_x86_64-windows b03f477a1943673e02aca0f570e8030dffd536ce1f45cbc4d3326ec31159562e)
set(_zig_aarch64-windows 4789895bdb1e312a2ea73b2a7c0a0cc8d2ab62ba6976e834a7c54cf443377c15)
set(_zig_x86_64-linux 3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a)
set(_zig_aarch64-linux a1546d5646eb184437918d6635ca6b762a0e889eac09cef720ee7a1ed3fe7795)
set(_zig_x86_64-macos 9af07b20319fbd0c92ee46ad23e81d6a782b1aaea2cfb8dcbff35f1d2c7ddbb7)
set(_zig_aarch64-macos 75f1bc7a1e9852f17ec9a0c1895f767c4ec56d46bc8a834920eece1d0359dd8d)

# --- the host ----------------------------------------------------------------
cmake_host_system_information(RESULT _cpu QUERY OS_PLATFORM)
string(TOLOWER "${_cpu}" _cpu)
if(_cpu MATCHES "arm64|aarch64")
  set(_cpu aarch64)
else()
  set(_cpu x86_64)
endif()
if(CMAKE_HOST_WIN32)
  set(_hostos windows)
  set(_ext zip)
elseif(CMAKE_HOST_APPLE)
  set(_hostos macos)
  set(_ext tar.xz)
else()
  set(_hostos linux)
  set(_ext tar.xz)
endif()

# --- Zig ---------------------------------------------------------------------
function(_t3r_zig_mirrors out)
  t3r_toolchains_dir(root)
  set(list "${root}/zig-mirrors.txt")
  set(stale TRUE)
  if(EXISTS "${list}")
    file(TIMESTAMP "${list}" then "%s" UTC)
    string(TIMESTAMP now "%s" UTC)
    math(EXPR age "${now} - ${then}")
    if(age LESS 86400)
      set(stale FALSE)
    endif()
  endif()
  if(stale)
    file(DOWNLOAD "https://ziglang.org/download/community-mirrors.txt" "${list}.part" TLS_VERIFY ON
         INACTIVITY_TIMEOUT 20 TIMEOUT 60 STATUS st)
    list(GET st 0 code)
    file(SIZE "${list}.part" size)
    if(code EQUAL 0 AND size GREATER 0)
      file(RENAME "${list}.part" "${list}")
    else()
      file(REMOVE "${list}.part")
    endif()
  endif()
  if(NOT EXISTS "${list}")
    set(list "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/zig-mirrors.txt")
  endif()
  file(STRINGS "${list}" mirrors REGEX "^https://")
  # Random order (Fisher-Yates).
  list(LENGTH mirrors n)
  set(shuffled "")
  while(n GREATER 0)
    string(RANDOM LENGTH 6 ALPHABET 123456789 r)  # no 0: no leading zeros for math()
    math(EXPR i "${r} % ${n}")
    list(GET mirrors ${i} m)
    list(REMOVE_AT mirrors ${i})
    list(APPEND shuffled "${m}")
    math(EXPR n "${n} - 1")
  endwhile()
  set(${out} "${shuffled}" PARENT_SCOPE)
endfunction()

if(NOT ZIG_EXE)
  set(_name zig-${_cpu}-${_hostos}-${T3R_ZIG_VERSION})
  t3r_toolchains_dir(_root)
  if(NOT EXISTS "${_root}/${_name}/.t3r-complete")
    _t3r_zig_mirrors(_mirrors)
    set(_urls "")
    foreach(m IN LISTS _mirrors)
      list(APPEND _urls "${m}/${_name}.${_ext}?source=thiefreshadowed")
    endforeach()
    list(APPEND _urls "https://ziglang.org/download/${T3R_ZIG_VERSION}/${_name}.${_ext}")
  else()
    set(_urls "unused/${_name}.${_ext}")
  endif()
  t3r_fetch_toolchain(${_name} SHA256 ${_zig_${_cpu}-${_hostos}} _zigdir URLS ${_urls})
  if(CMAKE_HOST_WIN32)
    set(ZIG_EXE "${_zigdir}/zig.exe")
  else()
    set(ZIG_EXE "${_zigdir}/zig")
  endif()
endif()

# --- the target --------------------------------------------------------------
if(NOT T3R_ZIG_TARGET)
  if(_hostos STREQUAL "windows")
    set(T3R_ZIG_TARGET ${_cpu}-windows-gnu)
  elseif(_hostos STREQUAL "macos")
    set(T3R_ZIG_TARGET ${_cpu}-macos)
  else()
    set(T3R_ZIG_TARGET ${_cpu}-linux-gnu.2.28)
  endif()
endif()
string(REGEX MATCH "^([^-]+)-([^-.]+)" _m "${T3R_ZIG_TARGET}")
set(CMAKE_SYSTEM_PROCESSOR "${CMAKE_MATCH_1}")
if(CMAKE_MATCH_2 STREQUAL "windows")
  set(CMAKE_SYSTEM_NAME Windows)
elseif(CMAKE_MATCH_2 STREQUAL "linux")
  set(CMAKE_SYSTEM_NAME Linux)
elseif(CMAKE_MATCH_2 STREQUAL "macos")
  set(CMAKE_SYSTEM_NAME Darwin)
else()
  message(FATAL_ERROR "zig.cmake: no CMake system for the Zig target ${T3R_ZIG_TARGET}")
endif()

# Zig is one program (zig cc / c++ / ar / ranlib / rc); CMake wants one per
# tool, so small wrappers are written into the build folder. Zig's cache (the
# C/C++ libraries it builds per target on first use) stays in build/toolchains.
t3r_toolchains_dir(_root)
set(_wd "${CMAKE_BINARY_DIR}/zig-wrappers")
file(MAKE_DIRECTORY "${_wd}")
function(_t3r_zig_wrapper name args out)
  if(CMAKE_HOST_WIN32)
    file(WRITE "${_wd}/${name}.bat"
         "@set \"ZIG_GLOBAL_CACHE_DIR=${_root}/zig-cache\"\r\n@\"${ZIG_EXE}\" ${args} %*\r\n")
    set(${out} "${_wd}/${name}.bat" PARENT_SCOPE)
  else()
    file(WRITE "${_wd}/${name}"
         "#!/bin/sh\nexport ZIG_GLOBAL_CACHE_DIR=\"${_root}/zig-cache\"\nexec \"${ZIG_EXE}\" ${args} \"$@\"\n")
    file(CHMOD "${_wd}/${name}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
         WORLD_READ WORLD_EXECUTE)
    set(${out} "${_wd}/${name}" PARENT_SCOPE)
  endif()
endfunction()
_t3r_zig_wrapper(zig-cc "cc -target ${T3R_ZIG_TARGET}" _cc)
_t3r_zig_wrapper(zig-cxx "c++ -target ${T3R_ZIG_TARGET}" _cxx)
_t3r_zig_wrapper(zig-ar "ar" _ar)
_t3r_zig_wrapper(zig-ranlib "ranlib" _ranlib)
_t3r_zig_wrapper(zig-rc "rc" _rc)
set(CMAKE_C_COMPILER "${_cc}")
set(CMAKE_CXX_COMPILER "${_cxx}")
set(CMAKE_AR "${_ar}" CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB "${_ranlib}" CACHE FILEPATH "" FORCE)
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(CMAKE_RC_COMPILER "${_rc}")
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
# Zig has no clang-scan-deps (C++20 module scanning); the project uses no modules.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
