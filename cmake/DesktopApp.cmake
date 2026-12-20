# The game for a desktop other than Windows, and iOS: ThiefReshadowed, the 64-bit host
# over the Win32 compatibility layer (src/platform/win32), in an SDL3 window
# (src/desktop). Into <build>/dist, with its t3r.ini: on Linux a program
# (LinuxDesktop.cmake), on macOS and iOS ThiefReshadowed.app (MacApp.cmake,
# IosApp.cmake).

include_guard(GLOBAL)
if(APPLE)
  set(T3R_SDL3_DESKTOP ON)
  include("${CMAKE_CURRENT_LIST_DIR}/SDL3.cmake")
else()
  include("${CMAKE_CURRENT_LIST_DIR}/LinuxDesktop.cmake")
endif()

# The window, sound and controllers: SDL's own headers, not the controller
# stand-in (src/platform/pad) the game's side is built with.
add_library(t3r_desktop STATIC src/desktop/game.cpp src/desktop/game_files.cpp)
target_include_directories(t3r_desktop BEFORE PRIVATE src/platform/win32)
target_compile_definitions(t3r_desktop PRIVATE T3R_HLE)
target_compile_options(t3r_desktop PRIVATE ${T3R_WARNINGS} ${T3R_VK_WARNINGS} -Wno-ignored-attributes -Wno-unknown-pragmas)
target_link_libraries(t3r_desktop PRIVATE t3r_core t3r_vulkan_headers SDL3::SDL3-static)

add_executable(ThiefReshadowed
  src/desktop/main.cpp
  ${T3R_HLE_SOURCES}
  src/host/d3d8_vulkan.cpp
  src/platform/win32/kernel.cpp
  src/platform/win32/user.cpp
  src/platform/win32/dsound.cpp
  src/platform/win32/dinput.cpp
  src/platform/pad/pad.cpp
  $<$<BOOL:${T3R_TARGET_IOS}>:src/platform/touch_controls.cpp>)
target_include_directories(ThiefReshadowed BEFORE PRIVATE src/platform/win32 src/platform/pad)
target_compile_definitions(ThiefReshadowed PRIVATE T3R_HLE)
# The Windows code's habits (unused parameters and labels, __stdcall, ...).
target_compile_options(ThiefReshadowed PRIVATE ${T3R_VK_WARNINGS} -Wno-unused-parameter -Wno-ignored-attributes
                       -Wno-unknown-pragmas -Wno-missing-field-initializers)
target_link_libraries(ThiefReshadowed PRIVATE t3r_desktop t3r_game t3r_core t3r_render_vk)
if(T3R_TARGET_IOS)
  include("${CMAKE_CURRENT_LIST_DIR}/IosApp.cmake")
elseif(APPLE)
  include("${CMAKE_CURRENT_LIST_DIR}/MacApp.cmake")
else()
  set_target_properties(ThiefReshadowed PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${T3R_DIST_DIR}"
    LINK_OPTIONS "-Wl,-s")  # the recompiled code's symbols are 200 MB
endif()
file(MAKE_DIRECTORY "${T3R_DIST_DIR}")
set(T3R_GAME_DIR_NATIVE "${T3R_GAME_DIR}")
if(T3R_TARGET_IOS)
  set(T3R_GAME_DIR_NATIVE "C:\\T3")  # the app's own files
endif()
configure_file(config/t3r.ini.in "${T3R_DIST_DIR}/t3r.ini.default" @ONLY)
if(NOT EXISTS "${T3R_DIST_DIR}/t3r.ini")
  configure_file(config/t3r.ini.in "${T3R_DIST_DIR}/t3r.ini" @ONLY)
endif()
