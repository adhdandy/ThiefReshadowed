#pragma once
// What the compatibility layer (windows.h in this folder) needs from the
// platform's app, and what the app gives it: on Android src/android/game.cpp,
// on Linux, macOS and iOS src/desktop/game.cpp.
#include <cstddef>
#include <cstdint>
#include <string>

#ifdef __ANDROID__
struct AAssetManager;
#endif

namespace t3r::win32 {

// Called by ExitProcess before the process ends.
void OnExitProcess(unsigned code);

// Makes the built-in "DLLs" loadable (LoadLibrary, GetProcAddress):
// dsound.dll (dsound.cpp).
void RegisterDirectSound();
// d3d8.dll (host/d3d8_vulkan.cpp).
void RegisterDirect3D8();

// DirectInput's keyboard and mouse (dinput.cpp), fed by user.cpp: a key by
// DIK code, relative mouse motion and wheel, a mouse button.
void DirectInputKey(int dik, bool down);
void DirectInputMouse(int dx, int dy, int dz);
void DirectInputButton(int button, bool down);

#ifdef __ANDROID__
// The packaged game files: the assets under game/, listed in game/.index
// (package_data.py). Returns how many, -1 without an index.
int LoadPackedFiles(AAssetManager* assets);
#else
// The game's files where they are on the host (src/desktop/game_files.cpp):
// rel is the lower-case path below the game root, '/'-separated. A later
// call for the same path replaces the earlier one (a mod's file). They are
// only read: a file the game writes goes to the data folder. Before the
// game starts.
void AddGameFile(const std::string& rel, const std::string& hostFile, int64_t size);
void AddGameText(const std::string& rel, const std::string& text);
#endif

// What a desktop app gives the layer; null where there is nothing to do it
// (Android). Called on the game's threads.
struct Desktop {
  // Opens the sound output, which calls mix(out, frames) for stereo floats
  // from then on; its rate, 0 when there is none.
  int (*openAudio)(void (*mix)(float* out, int frames)) = nullptr;
  // The mouse pointer's picture (ARGB, w * h), known by id from then on.
  void (*makeCursor)(uintptr_t id, const uint32_t* argb, int w, int h, int hotX, int hotY) = nullptr;
  void (*destroyCursor)(uintptr_t id) = nullptr;
  void (*setCursor)(uintptr_t id) = nullptr;  // 0: hidden
  void (*movePointer)(int x, int y) = nullptr;  // screen pixels
  void (*messageBox)(const char* title, const char* text) = nullptr;
  // After each frame the game presents.
  void (*presented)() = nullptr;
  // Whether the app has to leave the GPU alone (in the background on iOS),
  // and the wait until it need not.
  bool (*hidden)() = nullptr;
  void (*waitShown)() = nullptr;
  // A VkInstance and VkSurfaceKHR*; the VkResult. And the instance
  // extensions it needs.
  int (*createSurface)(void* instance, void* surface) = nullptr;
  const char* const* (*surfaceExtensions)(uint32_t* count) = nullptr;
};
extern Desktop g_desktop;

}  // namespace t3r::win32
