# Toolchain: Android, through the NDK (the CMakePresets "android-arm64"
# preset). The NDK comes from, in order:
#   ANDROID_NDK (CMake variable or environment variable), ANDROID_NDK_HOME,
#   or else the pinned release below, downloaded once into build/toolchains
#   for the machine it builds on (Windows, Linux or macOS; ~700-930 MB).
# Google distributes the NDK under the Android Software Development Kit
# License Agreement (https://developer.android.com/studio/terms); a build
# that downloads it uses it under those terms.
#
# ANDROID_ABI (default arm64-v8a) and ANDROID_PLATFORM (default android-26)
# are passed on to the NDK's own toolchain file.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/FetchToolchain.cmake")

set(T3R_NDK_VERSION r30)  # ndk;30.0.16248370
if(NOT ANDROID_NDK)
  if(DEFINED ENV{ANDROID_NDK} AND EXISTS "$ENV{ANDROID_NDK}")
    set(ANDROID_NDK "$ENV{ANDROID_NDK}")
  elseif(DEFINED ENV{ANDROID_NDK_HOME} AND EXISTS "$ENV{ANDROID_NDK_HOME}")
    set(ANDROID_NDK "$ENV{ANDROID_NDK_HOME}")
  else()
    # SHA-1 sums from Google's SDK repository manifest
    # (https://dl.google.com/android/repository/repository2-3.xml).
    if(CMAKE_HOST_WIN32)
      set(_host windows)
      set(_sha1 9bf167a1985fa7d4a036186b78f702eab9179408)
    elseif(CMAKE_HOST_APPLE)
      set(_host darwin)
      set(_sha1 c060be96767eefbb8e0a27796d6f43115fc1a0c4)
    else()
      set(_host linux)
      set(_sha1 5107f898313790e449e87eee2183d9a20602dee9)
    endif()
    t3r_fetch_toolchain(android-ndk-${T3R_NDK_VERSION} SHA1 ${_sha1} ANDROID_NDK
                        URLS "https://dl.google.com/android/repository/android-ndk-${T3R_NDK_VERSION}-${_host}.zip")
  endif()
endif()
set(ANDROID_NDK "${ANDROID_NDK}" CACHE PATH "Android NDK folder" FORCE)

if(NOT ANDROID_ABI)
  set(ANDROID_ABI arm64-v8a)
endif()
if(NOT ANDROID_PLATFORM)
  set(ANDROID_PLATFORM android-26)
endif()
include("${ANDROID_NDK}/build/cmake/android.toolchain.cmake")
