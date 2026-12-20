# SDL3 (libsdl-org/SDL, zlib licence): game controllers, and with
# T3R_SDL3_DESKTOP (cmake/DesktopApp.cmake) the window and the sound.
#
# Built from the pinned source release as a static library linked into
# ThiefReshadowed. On Windows only what controller input needs is enabled: joystick,
# gamepad (mappings, XInput/RawInput/WGI/HIDAPI drivers), haptic (rumble) and
# the event loop; audio, video, rendering, GPU, camera and dialogs are off.

include(FetchContent)

set(T3R_SDL3_VERSION "3.4.22")
set(T3R_SDL3_URL
    "https://github.com/libsdl-org/SDL/releases/download/release-${T3R_SDL3_VERSION}/SDL3-${T3R_SDL3_VERSION}.tar.gz")
set(T3R_SDL3_SHA256 "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427")

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
foreach(off AUDIO VIDEO RENDER GPU CAMERA DIALOG TRAY POWER SENSOR)
  set(SDL_${off} OFF CACHE BOOL "" FORCE)
endforeach()
foreach(on JOYSTICK HAPTIC HIDAPI)
  set(SDL_${on} ON CACHE BOOL "" FORCE)
endforeach()
if(T3R_SDL3_DESKTOP AND T3R_TARGET_IOS)
  # UIKit (always with video there) and CoreAudio.
  foreach(on AUDIO VIDEO VULKAN)
    set(SDL_${on} ON CACHE BOOL "" FORCE)
  endforeach()
  foreach(off OPENGL OPENGLES METAL OFFSCREEN)
    set(SDL_${off} OFF CACHE BOOL "" FORCE)
  endforeach()
elseif(T3R_SDL3_DESKTOP AND APPLE)
  # Cocoa and CoreAudio; Vulkan is MoltenVK's, in the app.
  foreach(on AUDIO VIDEO COCOA VULKAN)
    set(SDL_${on} ON CACHE BOOL "" FORCE)
  endforeach()
  foreach(off OPENGL OPENGLES METAL OFFSCREEN X11)
    set(SDL_${off} OFF CACHE BOOL "" FORCE)
  endforeach()
elseif(T3R_SDL3_DESKTOP)
  # X11 (Wayland desktops run it through XWayland), PulseAudio (PipeWire's
  # too) and ALSA, all loaded at run time; the drawing is the game's own.
  foreach(on AUDIO VIDEO X11 VULKAN PULSEAUDIO ALSA)
    set(SDL_${on} ON CACHE BOOL "" FORCE)
  endforeach()
  foreach(off WAYLAND KMSDRM OPENGL OPENGLES OFFSCREEN JACK SNDIO PIPEWIRE OSS IBUS DBUS LIBURING)
    set(SDL_${off} OFF CACHE BOOL "" FORCE)
  endforeach()
endif()

FetchContent_Declare(SDL3
  URL "${T3R_SDL3_URL}"
  URL_HASH "SHA256=${T3R_SDL3_SHA256}"
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  EXCLUDE_FROM_ALL)
message(STATUS "SDL3 ${T3R_SDL3_VERSION} (static)")
FetchContent_MakeAvailable(SDL3)
