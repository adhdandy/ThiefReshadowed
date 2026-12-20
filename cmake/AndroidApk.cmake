# The Android app: libthiefreshadowed.so (src/android) packaged into a signed debug
# APK, <build>/ThiefReshadowed.apk, by tools/android/package_apk.py.
#
# With T3R_HOST hle (the default for 64-bit Android) the library is the game
# (src/android/game.cpp); with none, the self-check (src/android/main.cpp).
#
# The app is a NativeActivity with a little Java (src/android/java).
# Packaging needs pieces of the Android SDK and a JDK:
#   - SDK build-tools (aapt2, d8, zipalign, apksigner) and one SDK platform
#     (android.jar), pinned below and downloaded once into build/toolchains
#     like the NDK (cmake/toolchains/android.cmake), SHA-1 checked against
#     Google's SDK repository manifest. ANDROID_HOME / ANDROID_SDK_ROOT is used
#     instead when it has those versions. Google distributes them under the
#     Android Software Development Kit License Agreement
#     (https://developer.android.com/studio/terms).
#   - a JDK, 17 or later (javac, and for d8, apksigner and keytool): JAVA_HOME or java on PATH.
# The APK is signed with ~/.android/debug.keystore when there is one (the
# Android Studio debug key, so installs replace each other), or else with a
# debug key made once in build/android-debug.keystore.
#
# With T3R_ANDROID_GAME_DATA (on by default) the game's own files (Content and
# System from T3R_GAME_DIR, your install) and the mods found in mods/ (as the
# Windows host finds and orders them, applied at build time) go into split APKs beside it,
# ThiefReshadowed-data0.apk, ThiefReshadowed-data1.apk, ... (tools/android/package_data.py),
# and the base APK then requires them:
#   python tools/android/deploy.py   (adb install-multiple, then starts it)
# Those APKs hold your copy of the game: they are for your own devices, not
# to be shared.
#
# T3R_ANDROID_APK=OFF builds only the library.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/toolchains/FetchToolchain.cmake")

option(T3R_ANDROID_APK "Package the Android app into an APK" ON)
option(T3R_ANDROID_GAME_DATA "Package the game files and mods into the app (split APKs)" ON)
set(T3R_MODS_DIR "${CMAKE_SOURCE_DIR}/mods" CACHE PATH "Folder of mod folders to package for Android")
set(T3R_ANDROID_EXCLUDE_MODS "" CACHE STRING "Mod folder names not to package for Android (a ;-list)")
set(_exclude_mods)
foreach(_mod IN LISTS T3R_ANDROID_EXCLUDE_MODS)
  list(APPEND _exclude_mods --exclude-mod "${_mod}")
endforeach()
set(T3R_ANDROID_SPLIT_MB 1000 CACHE STRING "Largest game data split APK, in MB")

# Cloud saves
set(T3R_GOOGLE_CLIENT "" CACHE STRING "Google client for cloud saves (launcher/google_client.py)")
set(_google_client_file "${CMAKE_SOURCE_DIR}/launcher/google_client.enc")
if(NOT "$ENV{T3R_GOOGLE_CLIENT}" STREQUAL "")
  set_property(CACHE T3R_GOOGLE_CLIENT PROPERTY VALUE "$ENV{T3R_GOOGLE_CLIENT}")
elseif(EXISTS "${_google_client_file}")
  file(STRINGS "${_google_client_file}" _google_client LIMIT_COUNT 1)
  set_property(CACHE T3R_GOOGLE_CLIENT PROPERTY VALUE "${_google_client}")
  set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_google_client_file}")
endif()
if(NOT T3R_GOOGLE_CLIENT MATCHES "^[A-Za-z0-9_-]*$")
  message(FATAL_ERROR "T3R_GOOGLE_CLIENT is not what launcher/google_client.py writes.")
endif()

set(T3R_APPLICATION_ID "org.thiefreshadowed" CACHE STRING "Android application id")
set(T3R_ANDROID_BUILD_TOOLS 37.0.0)
set(T3R_ANDROID_COMPILE_SDK 37.0)  # platforms;android-37.0 (r02)
string(REGEX REPLACE "[.].*" "" T3R_ANDROID_TARGET_SDK "${T3R_ANDROID_COMPILE_SDK}")
string(REGEX REPLACE "^android-" "" T3R_ANDROID_MIN_SDK "${ANDROID_PLATFORM}")
math(EXPR T3R_APK_VERSION_CODE "${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")

# --- The native library -----------------------------------------------------
add_library(t3r_native_app_glue STATIC "${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c")
target_include_directories(t3r_native_app_glue PUBLIC "${ANDROID_NDK}/sources/android/native_app_glue")
target_compile_options(t3r_native_app_glue PRIVATE -w)

if(T3R_HOST STREQUAL "hle")
  # The game: the 64-bit host over the Win32 compatibility layer, whose
  # windows.h (and dsound.h, dinput.h, SDL3/SDL.h) come first on the path.
  add_library(thiefreshadowed SHARED
    src/android/game.cpp
    src/platform/touch_controls.cpp
    src/android/cloud_saves.cpp
    ${T3R_HLE_SOURCES}
    src/host/d3d8_vulkan.cpp
    src/platform/win32/kernel.cpp
    src/platform/win32/user.cpp
    src/platform/win32/dsound.cpp
    src/platform/win32/dinput.cpp
    src/platform/pad/pad.cpp)
  target_include_directories(thiefreshadowed BEFORE PRIVATE src/platform/win32 src/platform/pad)
  target_compile_definitions(thiefreshadowed PRIVATE T3R_HLE $<$<NOT:$<STREQUAL:${T3R_GOOGLE_CLIENT},>>:T3R_CLOUD_SAVES>)
  # The Windows code's habits (unused parameters and labels, __stdcall, ...).
  target_compile_options(thiefreshadowed PRIVATE ${T3R_VK_WARNINGS} -Wno-unused-parameter -Wno-ignored-attributes
                         -Wno-unknown-pragmas -Wno-missing-field-initializers)
  target_link_libraries(thiefreshadowed PRIVATE t3r_native_app_glue t3r_game t3r_core t3r_render_vk android log aaudio z)
else()
  # The self-check (src/android/main.cpp).
  add_library(thiefreshadowed SHARED src/android/main.cpp src/core/self_check.cpp src/core/host_unported.cpp)
  target_compile_options(thiefreshadowed PRIVATE ${T3R_WARNINGS})
  target_link_libraries(thiefreshadowed PRIVATE t3r_native_app_glue t3r_game t3r_core android log)
endif()
# NativeActivity looks ANativeActivity_onCreate up by name: keep the glue's.
target_link_options(thiefreshadowed PRIVATE "-u" "ANativeActivity_onCreate")

if(NOT T3R_ANDROID_APK)
  return()
endif()

# --- SDK pieces ---------------------------------------------------------------
set(_sdk "")
foreach(_candidate IN ITEMS "$ENV{ANDROID_HOME}" "$ENV{ANDROID_SDK_ROOT}")
  if(_candidate AND EXISTS "${_candidate}/build-tools/${T3R_ANDROID_BUILD_TOOLS}"
     AND EXISTS "${_candidate}/platforms/android-${T3R_ANDROID_COMPILE_SDK}/android.jar")
    set(_sdk "${_candidate}")
    break()
  endif()
endforeach()
if(_sdk)
  set(T3R_ANDROID_BUILD_TOOLS_DIR "${_sdk}/build-tools/${T3R_ANDROID_BUILD_TOOLS}")
  set(T3R_ANDROID_PLATFORM_DIR "${_sdk}/platforms/android-${T3R_ANDROID_COMPILE_SDK}")
else()
  # SHA-1 sums from https://dl.google.com/android/repository/repository2-3.xml.
  if(CMAKE_HOST_WIN32)
    set(_host windows)
    set(_sha1 e9c97e26b5b5678002e9d3fed632c841ae62d99f)
  elseif(CMAKE_HOST_APPLE)
    set(_host macosx)
    set(_sha1 eb080751b2b2028eb3604f571027d6f7b3c46321)
  else()
    set(_host linux)
    set(_sha1 70954e99f4c3d9d46ee70fa32624672fe7cd6ebe)
  endif()
  t3r_fetch_toolchain(android-build-tools-${T3R_ANDROID_BUILD_TOOLS} SHA1 ${_sha1} T3R_ANDROID_BUILD_TOOLS_DIR
                      URLS "https://dl.google.com/android/repository/build-tools_r37_${_host}.zip")
  t3r_fetch_toolchain(android-platform-${T3R_ANDROID_COMPILE_SDK} SHA1 ed8ebf7f8822a4de5686d427f237d2fa30ff7410
                      T3R_ANDROID_PLATFORM_DIR
                      URLS "https://dl.google.com/android/repository/platform-37.0_r02.zip")
endif()
set(_exe "${CMAKE_HOST_EXECUTABLE_SUFFIX}")
set(T3R_AAPT2 "${T3R_ANDROID_BUILD_TOOLS_DIR}/aapt2${_exe}")
set(T3R_ZIPALIGN "${T3R_ANDROID_BUILD_TOOLS_DIR}/zipalign${_exe}")
set(T3R_APKSIGNER_JAR "${T3R_ANDROID_BUILD_TOOLS_DIR}/lib/apksigner.jar")
set(T3R_D8_JAR "${T3R_ANDROID_BUILD_TOOLS_DIR}/lib/d8.jar")
set(T3R_ANDROID_JAR "${T3R_ANDROID_PLATFORM_DIR}/android.jar")
foreach(_f IN ITEMS T3R_AAPT2 T3R_ZIPALIGN T3R_APKSIGNER_JAR T3R_D8_JAR T3R_ANDROID_JAR)
  if(NOT EXISTS "${${_f}}")
    message(FATAL_ERROR "Android SDK file missing: ${${_f}}")
  endif()
endforeach()

# --- Java -------------------------------------------------------------------------
find_package(Java 17 COMPONENTS Runtime Development)
if(NOT Java_JAVA_EXECUTABLE OR NOT Java_JAVAC_EXECUTABLE)
  message(FATAL_ERROR "Packaging the APK needs a JDK, 17 or later (JAVA_HOME or java and javac on PATH); "
                      "or configure with -DT3R_ANDROID_APK=OFF to build only libthiefreshadowed.so.")
endif()
# keytool sits beside the real java, which a PATH entry may only point to.
execute_process(COMMAND "${Java_JAVA_EXECUTABLE}" -XshowSettings:properties -version
                ERROR_VARIABLE _props OUTPUT_QUIET)
string(REGEX MATCH "java\\.home = ([^\r\n]+)" _ "${_props}")
find_program(T3R_KEYTOOL keytool HINTS "${CMAKE_MATCH_1}/bin" NO_DEFAULT_PATH)
find_program(T3R_KEYTOOL keytool)
if(NOT T3R_KEYTOOL)
  message(FATAL_ERROR "keytool was not found next to ${Java_JAVA_EXECUTABLE}; use a full JDK.")
endif()

if(EXISTS "$ENV{HOME}/.android/debug.keystore")
  set(_keystore "$ENV{HOME}/.android/debug.keystore")
elseif(EXISTS "$ENV{USERPROFILE}/.android/debug.keystore")
  set(_keystore "$ENV{USERPROFILE}/.android/debug.keystore")
else()
  set(_keystore "${CMAKE_SOURCE_DIR}/build/android-debug.keystore")
endif()
file(TO_CMAKE_PATH "${_keystore}" _keystore)

# --- The APK ----------------------------------------------------------------------
if(T3R_ANDROID_GAME_DATA)
  # The data splits must be installed with it.
  set(T3R_APK_SPLIT_REQUIRED " android:isSplitRequired=\"true\"")
else()
  set(T3R_APK_SPLIT_REQUIRED "")
endif()
set(_manifest "${CMAKE_CURRENT_BINARY_DIR}/android/AndroidManifest.xml")
configure_file(src/android/AndroidManifest.xml.in "${_manifest}" @ONLY)
set(T3R_APK "${CMAKE_BINARY_DIR}/ThiefReshadowed.apk")
set(_res "${CMAKE_SOURCE_DIR}/src/android/res")  # the icon
file(GLOB_RECURSE _java_files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/android/java/*.java")
file(GLOB_RECURSE _res_files CONFIGURE_DEPENDS "${_res}/*.xml")
add_custom_command(
  OUTPUT "${T3R_APK}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/android/package_apk.py"
          --out "${T3R_APK}" --manifest "${_manifest}" --res "${_res}" --android-jar "${T3R_ANDROID_JAR}"
          --min-sdk ${T3R_ANDROID_MIN_SDK} --target-sdk ${T3R_ANDROID_TARGET_SDK}
          --lib "${ANDROID_ABI}=$<TARGET_FILE:thiefreshadowed>"
          --strip "${CMAKE_STRIP}"
          --java-src "${CMAKE_SOURCE_DIR}/src/android/java" --javac "${Java_JAVAC_EXECUTABLE}" --d8-jar "${T3R_D8_JAR}"
          --aapt2 "${T3R_AAPT2}" --zipalign "${T3R_ZIPALIGN}" --apksigner-jar "${T3R_APKSIGNER_JAR}"
          --java "${Java_JAVA_EXECUTABLE}" --keytool "${T3R_KEYTOOL}" --keystore "${_keystore}"
  DEPENDS thiefreshadowed "${_manifest}" ${_res_files} ${_java_files} "${CMAKE_SOURCE_DIR}/tools/android/package_apk.py"
  COMMENT "Packaging ThiefReshadowed.apk"
  VERBATIM)
add_custom_target(t3r_apk ALL DEPENDS "${T3R_APK}")
message(STATUS "Android app: ${T3R_APK} (${T3R_APPLICATION_ID}, SDK ${T3R_ANDROID_MIN_SDK}-${T3R_ANDROID_TARGET_SDK})")

# --- The game data ----------------------------------------------------------------
# Always run: the script looks at the files and does nothing when they and
# the settings are unchanged (the game folder has too many files to list as
# dependencies). After t3r_apk, which makes the signing key the first time.
if(T3R_ANDROID_GAME_DATA)
  add_custom_target(t3r_apk_data ALL
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/android/package_data.py"
            --game-dir "${T3R_GAME_DIR}" --mods-dir "${T3R_MODS_DIR}" --out-dir "${CMAKE_BINARY_DIR}"
            ${_exclude_mods}
            --split-size ${T3R_ANDROID_SPLIT_MB}
            --package ${T3R_APPLICATION_ID} --version-code ${T3R_APK_VERSION_CODE} --version-name ${PROJECT_VERSION}
            --min-sdk ${T3R_ANDROID_MIN_SDK} --target-sdk ${T3R_ANDROID_TARGET_SDK} --android-jar "${T3R_ANDROID_JAR}"
            --aapt2 "${T3R_AAPT2}" --zipalign "${T3R_ZIPALIGN}" --apksigner-jar "${T3R_APKSIGNER_JAR}"
            --java "${Java_JAVA_EXECUTABLE}" --keytool "${T3R_KEYTOOL}" --keystore "${_keystore}"
    COMMENT "Packaging the game data and mods"
    USES_TERMINAL
    VERBATIM)
  add_dependencies(t3r_apk_data t3r_apk)
  message(STATUS "Android game data: ${T3R_GAME_DIR} + mods in ${T3R_MODS_DIR}, split APKs of up to ${T3R_ANDROID_SPLIT_MB} MB")
endif()
