# SDL3 for the Linux desktop program (cmake/DesktopApp.cmake).
#
# SDL3 is built in and loads X11, PulseAudio and ALSA at run time, so the
# program starts on any distribution with those. Building it takes their
# headers: from the Debian 11 sysroot the Chromium project publishes, pinned
# (SHA-256) and downloaded once into build/toolchains (19 MB); only these
# headers and library files are unpacked. Nothing is installed on the
# machine, and any host can build it.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/toolchains/FetchToolchain.cmake")

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
  set(_debian amd64)
  set(_triple x86_64-linux-gnu)
  set(_sha256 f851add76bdae472fb6c94b4f920bc4a132d85ac607951391297f636af7e934e)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
  set(_debian arm64)
  set(_triple aarch64-linux-gnu)
  set(_sha256 278c36fe3a785d7f89fbe3f46956899a3bd49fe665f68dc667d6f626a951fcd6)
else()
  message(FATAL_ERROR "The Linux app is built for x86_64 and aarch64, not ${CMAKE_SYSTEM_PROCESSOR}.")
endif()
set(_names X11 Xext Xcursor Xi Xfixes Xrandr Xrender Xss Xtst asound pulse)
set(_patterns "./usr/include/X11/*" "./usr/include/xcb/*" "./usr/include/alsa/*" "./usr/include/pulse/*")
foreach(_n IN LISTS _names)
  list(APPEND _patterns "./usr/lib/${_triple}/lib${_n}.so.*.*.*")
endforeach()
t3r_fetch_toolchain(linux-desktop-${_debian} SHA256 ${_sha256} _desktop
                    URLS "https://commondatastorage.googleapis.com/chrome-linux-sysroot/${_sha256}"
                    PATTERNS ${_patterns})
set(T3R_LINUX_INCLUDE "${_desktop}/include")
set(T3R_LINUX_LIBS "${_desktop}/lib/${_triple}")

# What SDL's configuration looks for. The libraries under their run-time
# names (libX11.so.6), which SDL then loads.
foreach(_n IN LISTS _names)
  file(GLOB _file "${T3R_LINUX_LIBS}/lib${_n}.so.*.*.*")
  string(REGEX REPLACE "(\\.so\\.[0-9]+)\\..*$" "\\1" _soname "${_file}")
  if(NOT _file OR _file MATCHES ";")
    message(FATAL_ERROR "lib${_n} is not in ${T3R_LINUX_LIBS}")
  endif()
  if(NOT EXISTS "${_soname}")
    file(COPY_FILE "${_file}" "${_soname}")
  endif()
  string(TOUPPER "${_n}" _upper)
  set(${_upper}_LIB "${_soname}" CACHE FILEPATH "" FORCE)
  set(X11_${_n}_LIB "${_soname}" CACHE FILEPATH "" FORCE)
endforeach()
set(ALSA_LIBRARY "${ASOUND_LIB}" CACHE FILEPATH "" FORCE)
set(ALSA_INCLUDE_DIR "${T3R_LINUX_INCLUDE}" CACHE PATH "" FORCE)
set(X11_INCLUDEDIR "${T3R_LINUX_INCLUDE}" CACHE PATH "" FORCE)
set(X11_X11_INCLUDE_PATH "${T3R_LINUX_INCLUDE}" CACHE PATH "" FORCE)
set(CMAKE_INCLUDE_PATH "${T3R_LINUX_INCLUDE}")
set(CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/linux-sdl" ${CMAKE_MODULE_PATH})
# Stays set when building from Windows, and SDL goes by it.
unset(WIN32)
# zig cc on Windows takes a precompiled header for something to link.
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(T3R_SDL3_DESKTOP ON)
include("${CMAKE_CURRENT_LIST_DIR}/SDL3.cmake")
list(REMOVE_ITEM CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/linux-sdl")
