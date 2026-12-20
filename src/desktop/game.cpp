// The SDL3 program running the game (Linux, macOS, iOS): the 64-bit host (src/hle)
// over the Win32 compatibility layer (src/platform/win32), in an SDL3 window.
//
// The main thread has the window, its events, the pointer and the
// controllers; the game runs on threads of its own and reaches this side
// through win32::g_desktop. The game sees its install at C:\T3: the files of
// the installed game and the mods (game_files.cpp), read where they are.
//
// t3r.ini, t3r.log, the mods folder and what the game writes (game/ and
// drive_c/, the saves among them) are next to the program, or in
// ~/.local/share/thiefreshadowed when that folder cannot be written. On macOS
// next to ThiefReshadowed.app, or in ~/Library/Application Support/thiefreshadowed.
//
// The window follows t3r.ini's [Graphics], and the options screen as it
// changes it: Windowed is a window of the game's resolution, everything else
// the whole screen.
//
// On iOS (T3R_IOS, cmake/IosApp.cmake) the game's files and the mods are in
// the app, under game/, and the rest is in the app's Documents folder, which
// the Files app shows; a Mods folder made there is used too. A finger plays
// as on Android: the on-screen controls in gameplay
// (platform/touch_controls.cpp), the mouse elsewhere, a finger held on a movie
// skips it, and a swipe in from the left edge is Esc. Nothing is drawn while another app has the screen.
#include <windows.h>

#include <SDL3/SDL.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "common/config.h"
#include "common/log.h"
#include "desktop/game_files.h"
#include "hle/hle.h"
#include "platform/pad/pad.h"
#ifdef T3R_IOS
#include "platform/touch_controls.h"
#endif
#include "platform/win32/platform.h"
#include "render/vulkan/vk.h"

#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>  // after vulkan.h

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int);

namespace {
namespace win32 = t3r::win32;

SDL_Window* g_window = nullptr;

// The layer's wide strings hold a path's or setting's bytes, one in each
// character.
std::wstring Wide(const std::string& s) {
  std::wstring w;
  for (unsigned char c : s) w += static_cast<wchar_t>(c);
  return w;
}
std::string Bytes(const std::wstring& w) {
  std::string s;
  for (wchar_t c : w) s += static_cast<char>(c);
  return s;
}

// Runs fn on the main thread and waits for it.
template <typename F>
void OnMain(F fn) {
  SDL_RunOnMainThread([](void* f) { (*static_cast<F*>(f))(); }, &fn, true);
}
// The same without waiting.
template <typename F>
void PostMain(F fn) {
  SDL_RunOnMainThread(
      [](void* f) {
        (*static_cast<F*>(f))();
        delete static_cast<F*>(f);
      },
      new F(std::move(fn)), false);
}

// --- the window -------------------------------------------------------------------
struct WindowMode {
  bool windowed = false;
  int width = 0, height = 0;  // of a window's inside, in pixels
  bool operator==(const WindowMode&) const = default;
};
WindowMode g_mode;
int g_desktopW = 0, g_desktopH = 0;

// As hle/d3d8.cpp's TargetMode sizes the back buffer.
WindowMode ModeFor(bool borderless, bool windowed, int customW, int customH) {
  WindowMode m;
#ifndef T3R_IOS
  m.windowed = windowed && !borderless;
#endif
  if (!m.windowed) return m;
  const bool custom = customW > 0 && customH > 0;
  m.width = custom ? customW : (g_desktopW * 3 / 4 & ~1);
  m.height = custom ? customH : (g_desktopH * 3 / 4 & ~1);
  return m;
}

// Pixels in one of the window's own units (more than 1 on a scaled display).
float Density() {
  const float d = g_window ? SDL_GetWindowPixelDensity(g_window) : 1.f;
  return d > 0 ? d : 1.f;
}

void ReadDesktop() {
  const SDL_DisplayID display = g_window ? SDL_GetDisplayForWindow(g_window) : SDL_GetPrimaryDisplay();
  const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display ? display : SDL_GetPrimaryDisplay());
  if (!mode) return;
  g_desktopW = static_cast<int>(std::lround(static_cast<float>(mode->w) * mode->pixel_density));
  g_desktopH = static_cast<int>(std::lround(static_cast<float>(mode->h) * mode->pixel_density));
#ifdef T3R_IOS
  if (g_desktopW < g_desktopH) std::swap(g_desktopW, g_desktopH);  // the app is landscape only
#endif
  win32::SetDesktopSize(g_desktopW, g_desktopH);
}

void ReadWindowSize() {
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(g_window, &w, &h);
#ifdef T3R_IOS
  if (w < h) return;  // before it has turned
  t3r::touch::SetTouchScreen(w, h);
#endif
  if (w > 0 && h > 0) win32::SetScreenSize(w, h);
}

void ApplyMode(const WindowMode& m) {
  if (m == g_mode) return;
  g_mode = m;
  SDL_SetWindowFullscreen(g_window, !m.windowed);
  if (m.windowed) {
    SDL_SyncWindow(g_window);  // a size set while still fullscreen can be lost
    const float d = Density();
    SDL_SetWindowSize(g_window, static_cast<int>(std::lround(static_cast<float>(m.width) / d)),
                      static_cast<int>(std::lround(static_cast<float>(m.height) / d)));
    SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  }
}

// --- the pointer ------------------------------------------------------------------
std::atomic<bool> g_gameplay{false};  // set after each frame, on the game's thread
bool g_focused = true;
std::map<uintptr_t, SDL_Cursor*> g_cursors;  // main thread
uintptr_t g_cursor = 0;
int g_warpX = -1, g_warpY = -1;

void ShowPointer() {
  const auto it = g_cursors.find(g_cursor);
  if (it == g_cursors.end()) {
    SDL_HideCursor();
    return;
  }
  SDL_SetCursor(it->second);
  SDL_ShowCursor();
}

void MakeCursor(uintptr_t id, const uint32_t* argb, int w, int h, int hotX, int hotY) {
  std::vector<uint32_t> pixels(argb, argb + static_cast<size_t>(w) * static_cast<size_t>(h));
  PostMain([=, pixels = std::move(pixels)]() mutable {
    SDL_Surface* s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_ARGB8888, pixels.data(), w * 4);
    SDL_Cursor* c = s ? SDL_CreateColorCursor(s, hotX, hotY) : nullptr;
    if (s) SDL_DestroySurface(s);
    if (!c) {
      T3R_LOG("window: no pointer picture: %s", SDL_GetError());
      return;
    }
    g_cursors[id] = c;
    if (id == g_cursor) ShowPointer();
  });
}
void DestroyPointer(uintptr_t id) {
  PostMain([id] {
    const auto it = g_cursors.find(id);
    if (it == g_cursors.end()) return;
    SDL_Cursor* const c = it->second;
    g_cursors.erase(it);
    if (id == g_cursor) ShowPointer();
    SDL_DestroyCursor(c);
  });
}
void SetPointer(uintptr_t id) {
  PostMain([id] {
    g_cursor = id;
    ShowPointer();
  });
}
void MovePointer(int x, int y) {
  PostMain([x, y] {
    if (!g_focused || SDL_GetWindowRelativeMouseMode(g_window)) return;
    g_warpX = x, g_warpY = y;
    SDL_WarpMouseInWindow(g_window, static_cast<float>(x) / Density(), static_cast<float>(y) / Density());
  });
}

// In gameplay the mouse only turns the view: hidden, and free of the
// screen's edges. Elsewhere it is the pointer, kept inside when the game
// asks ([Input] CaptureMouse).
void FollowGame() {
  const bool relative = g_gameplay && g_focused;
  if (relative != SDL_GetWindowRelativeMouseMode(g_window)) {
    SDL_SetWindowRelativeMouseMode(g_window, relative);
    POINT p;
    if (!relative && GetCursorPos(&p)) MovePointer(p.x, p.y);
  }
  const bool grab = !relative && g_focused && win32::PointerClipped();
  if (grab != SDL_GetWindowMouseGrab(g_window)) SDL_SetWindowMouseGrab(g_window, grab);
  const auto& d = t3r::hle::Display();
  ApplyMode(ModeFor(d.borderless, d.windowed, d.customWidth, d.customHeight));
}

void OnMotion(const SDL_MouseMotionEvent& e) {
  const float d = Density();
  const bool relative = SDL_GetWindowRelativeMouseMode(g_window);
  bool warped = false;
  if (!relative) {
    const int x = static_cast<int>(std::floor(e.x * d)), y = static_cast<int>(std::floor(e.y * d));
    win32::PostPointer(x, y);
    warped = std::abs(x - g_warpX) <= 1 && std::abs(y - g_warpY) <= 1;  // the game's own move
    g_warpX = g_warpY = -1;
  }
  if (warped) return;
  static float restX = 0, restY = 0;  // what is left of a step
  restX += e.xrel, restY += e.yrel;
  const int dx = static_cast<int>(restX), dy = static_cast<int>(restY);
  restX -= static_cast<float>(dx), restY -= static_cast<float>(dy);
  if (dx || dy) win32::PostMouseMotion(dx, dy);
}

void OnButton(const SDL_MouseButtonEvent& e) {
  const int button = e.button == SDL_BUTTON_LEFT ? 0 : e.button == SDL_BUTTON_RIGHT ? 1 : e.button == SDL_BUTTON_MIDDLE ? 2 : -1;
  if (button >= 0) win32::PostMouseButton(button, e.down);
}

// --- keys -------------------------------------------------------------------------
// By the key's place on the keyboard, as DirectInput has them; typed text
// comes by itself in the user's layout (OnText).
int VirtualKey(SDL_Scancode c) {
  if (c >= SDL_SCANCODE_A && c <= SDL_SCANCODE_Z) return 'A' + (c - SDL_SCANCODE_A);
  if (c >= SDL_SCANCODE_1 && c <= SDL_SCANCODE_9) return '1' + (c - SDL_SCANCODE_1);
  if (c >= SDL_SCANCODE_F1 && c <= SDL_SCANCODE_F12) return VK_F1 + (c - SDL_SCANCODE_F1);
  if (c >= SDL_SCANCODE_KP_1 && c <= SDL_SCANCODE_KP_9) return VK_NUMPAD0 + 1 + (c - SDL_SCANCODE_KP_1);
  switch (c) {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_KP_0: return VK_NUMPAD0;
    case SDL_SCANCODE_KP_PERIOD: return VK_DECIMAL;
    case SDL_SCANCODE_KP_DIVIDE: return VK_DIVIDE;
    case SDL_SCANCODE_KP_MULTIPLY: return VK_MULTIPLY;
    case SDL_SCANCODE_KP_MINUS: return VK_SUBTRACT;
    case SDL_SCANCODE_KP_PLUS: return VK_ADD;
    case SDL_SCANCODE_ESCAPE: return VK_ESCAPE;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: return VK_RETURN;
    case SDL_SCANCODE_SPACE: return VK_SPACE;
    case SDL_SCANCODE_TAB: return VK_TAB;
    case SDL_SCANCODE_BACKSPACE: return VK_BACK;
    case SDL_SCANCODE_DELETE: return VK_DELETE;
    case SDL_SCANCODE_INSERT: return VK_INSERT;
    case SDL_SCANCODE_HOME: return VK_HOME;
    case SDL_SCANCODE_END: return VK_END;
    case SDL_SCANCODE_PAGEUP: return VK_PRIOR;
    case SDL_SCANCODE_PAGEDOWN: return VK_NEXT;
    case SDL_SCANCODE_UP: return VK_UP;
    case SDL_SCANCODE_DOWN: return VK_DOWN;
    case SDL_SCANCODE_LEFT: return VK_LEFT;
    case SDL_SCANCODE_RIGHT: return VK_RIGHT;
    case SDL_SCANCODE_LSHIFT: return VK_LSHIFT;
    case SDL_SCANCODE_RSHIFT: return VK_RSHIFT;
    case SDL_SCANCODE_LCTRL: return VK_LCONTROL;
    case SDL_SCANCODE_RCTRL: return VK_RCONTROL;
    case SDL_SCANCODE_LALT: return VK_LMENU;
    case SDL_SCANCODE_RALT: return VK_RMENU;
    case SDL_SCANCODE_CAPSLOCK: return VK_CAPITAL;
    case SDL_SCANCODE_MINUS: return VK_OEM_MINUS;
    case SDL_SCANCODE_EQUALS: return VK_OEM_PLUS;
    case SDL_SCANCODE_LEFTBRACKET: return VK_OEM_4;
    case SDL_SCANCODE_RIGHTBRACKET: return VK_OEM_6;
    case SDL_SCANCODE_BACKSLASH: return VK_OEM_5;
    case SDL_SCANCODE_SEMICOLON: return VK_OEM_1;
    case SDL_SCANCODE_APOSTROPHE: return VK_OEM_7;
    case SDL_SCANCODE_COMMA: return VK_OEM_COMMA;
    case SDL_SCANCODE_PERIOD: return VK_OEM_PERIOD;
    case SDL_SCANCODE_SLASH: return VK_OEM_2;
    case SDL_SCANCODE_GRAVE: return VK_OEM_3;
    default: return 0;
  }
}

std::map<int, bool> g_held;  // virtual keys down, let go when the window loses the keyboard
void OnKey(const SDL_KeyboardEvent& e) {
  // A key with the Windows (Command) key held is the desktop's, not the game's.
  if (e.down && (e.mod & SDL_KMOD_GUI)) return;
  const int vk = VirtualKey(e.scancode);
  if (!vk) return;
  if (e.down) g_held[vk] = true;
  else g_held.erase(vk);
  win32::PostKey(vk, e.down);  // repeats as Windows sends them
}
void ReleaseKeys() {
  for (const auto& [vk, down] : g_held) win32::PostKey(vk, false);
  g_held.clear();
}

void OnText(const char* text) {
  for (wchar_t c : t3r::Widen(text))
    if (c >= 0x20 && c < 0x100) win32::PostChar(static_cast<unsigned>(c));  // the game's text is code page 1252
}

// --- controllers -------------------------------------------------------------------
std::mutex g_padLock;
std::map<SDL_JoystickID, SDL_Gamepad*> g_pads;

void Rumble(int32_t device, uint16_t low, uint16_t high, uint32_t ms) {
  std::lock_guard<std::mutex> lock(g_padLock);
  const auto it = g_pads.find(static_cast<SDL_JoystickID>(device));
  if (it != g_pads.end()) SDL_RumbleGamepad(it->second, low, high, ms);
}
void PadAdded(SDL_JoystickID id) {
  std::lock_guard<std::mutex> lock(g_padLock);
  if (g_pads.count(id)) return;
  if (SDL_Gamepad* pad = SDL_OpenGamepad(id)) {
    g_pads[id] = pad;
    t3r::pad::Connected(static_cast<int32_t>(id), SDL_GetGamepadName(pad));
  }
}
void PadRemoved(SDL_JoystickID id) {
  std::lock_guard<std::mutex> lock(g_padLock);
  const auto it = g_pads.find(id);
  if (it == g_pads.end()) return;
  t3r::pad::Disconnected(static_cast<int32_t>(id));
  SDL_CloseGamepad(it->second);
  g_pads.erase(it);
}

#ifdef T3R_IOS
// --- touch ------------------------------------------------------------------------
// As src/android/game.cpp has it: a press reaches the game a little after the
// pointer has moved under the finger, and is held for a few frames. Its menus
// move their focus to the item under the mouse once a frame and only then
// take a click.
using Clock = std::chrono::steady_clock;
constexpr auto kPressDelay = std::chrono::milliseconds(50);
constexpr auto kMinHold = std::chrono::milliseconds(80);
// A swipe that starts and ends here (of the width) is Esc.
constexpr float kEdge = 0.04f, kEdgeSwipe = 0.12f;

struct Finger {
  float x, y;  // pixels
};
std::map<SDL_FingerID, Finger> g_fingers;
std::map<SDL_FingerID, int32_t> g_fingerIds;  // the small numbers the controls know them by
struct {
  bool edge = false;       // the finger came from the left edge: no press unless it stays there
  float lastX = 0, lastY = 0;  // two fingers' midpoint
  bool button = false;     // the press is due or has been sent
  bool pressSent = false, releaseDue = false;
  Clock::time_point pressAt;
  bool skip = false;       // the finger is held to skip a movie (touch_controls.cpp)
  bool escape = false;     // Esc is down
  Clock::time_point escapeUp;
} g_touch;

void PumpTouch() {
  const auto now = Clock::now();
  if (g_touch.escape && now >= g_touch.escapeUp) {
    win32::PostKey(VK_ESCAPE, false);
    g_touch.escape = false;
  }
  if (!g_touch.button) return;
  if (!g_touch.pressSent && now >= g_touch.pressAt) {
    win32::PostMouseButton(0, true);
    g_touch.pressSent = true;
  }
  if (g_touch.releaseDue && now >= g_touch.pressAt + kMinHold) {
    win32::PostMouseButton(0, false);
    g_touch.button = g_touch.pressSent = g_touch.releaseDue = false;
  }
}
// Lets go of the button now (or never presses it).
void CancelTouchButton() {
  if (g_touch.pressSent) win32::PostMouseButton(0, false);
  g_touch.button = g_touch.pressSent = g_touch.releaseDue = false;
}
void PressAt(const Finger& f) {
  win32::PostPointer(static_cast<int>(f.x), static_cast<int>(f.y));
  g_touch.button = true;
  g_touch.pressAt = Clock::now() + kPressDelay;
}
void Midpoint(float* x, float* y) {
  *x = *y = 0;
  for (const auto& [id, f] : g_fingers) *x += f.x, *y += f.y;
  *x /= static_cast<float>(g_fingers.size()), *y /= static_cast<float>(g_fingers.size());
}

void LetGoOfTouch() {
  t3r::touch::TouchControlsRelease();
  CancelTouchButton();
  g_touch.skip = false;
  g_touch.edge = false;
  g_fingers.clear();
  g_fingerIds.clear();
}

void OnFinger(const SDL_TouchFingerEvent& e) {
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(g_window, &w, &h);
  const Finger f{e.x * static_cast<float>(w), e.y * static_cast<float>(h)};
  const bool down = e.type == SDL_EVENT_FINGER_DOWN, moved = e.type == SDL_EVENT_FINGER_MOTION;
  if (down) {
    int32_t id = 0;
    for (bool taken = true; taken; id += taken)
      taken = std::any_of(g_fingerIds.begin(), g_fingerIds.end(), [&](const auto& p) { return p.second == id; });
    g_fingerIds[e.fingerID] = id;
  }
  const auto known = g_fingerIds.find(e.fingerID);
  if (known == g_fingerIds.end()) return;
  const int32_t id = known->second;
  if (down || moved) g_fingers[e.fingerID] = f;
  else g_fingerIds.erase(known), t3r::touch::TouchControlUp(id);  // whatever the mode

  if (t3r::touch::TouchControlsActive()) {
    CancelTouchButton();  // of a finger from the menus
    g_touch.edge = false;
    if (down) t3r::touch::TouchControlDown(id, f.x, f.y);
    else if (moved) t3r::touch::TouchControlMove(id, f.x, f.y);
    else g_fingers.erase(e.fingerID);
    return;
  }
  if (down) {
    CancelTouchButton();
    g_touch.edge = false;
    if (g_fingers.size() > 1) Midpoint(&g_touch.lastX, &g_touch.lastY);  // looking, not clicking
    else if (t3r::touch::SkipHoldDown()) g_touch.skip = true;  // movies take no clicks: held, one skips
    else if (e.x < kEdge) g_touch.edge = true;
    else PressAt(f);
  } else if (moved) {
    if (g_fingers.size() > 1) {
      float x, y;
      Midpoint(&x, &y);
      win32::PostMouseMotion(static_cast<int>(x - g_touch.lastX), static_cast<int>(y - g_touch.lastY));
      g_touch.lastX = x, g_touch.lastY = y;
    } else if (!g_touch.edge) {
      win32::PostPointer(static_cast<int>(f.x), static_cast<int>(f.y));
    } else if (e.x > kEdgeSwipe) {
      g_touch.edge = false;
      if (!g_touch.escape) win32::PostKey(VK_ESCAPE, true);
      g_touch.escape = true;
      g_touch.escapeUp = Clock::now() + kMinHold;
    }
  } else {
    g_fingers.erase(e.fingerID);
    if (g_touch.skip && g_fingers.empty()) t3r::touch::SkipHoldUp(), g_touch.skip = false;
    if (e.type == SDL_EVENT_FINGER_CANCELED) CancelTouchButton();
    else if (g_touch.edge) PressAt(f);  // a tap there after all
    g_touch.edge = false;
    if (g_touch.button) g_touch.releaseDue = true;
    if (g_fingers.size() > 1) Midpoint(&g_touch.lastX, &g_touch.lastY);
  }
}

// --- the background ------------------------------------------------------------------
// iOS ends the GPU work of an app that has not the screen, which would lose
// the device: the game stops after the frame it is at, before the app
// returns from the system's call.
std::mutex g_shownLock;
std::condition_variable g_shownChanged;
bool g_hidden = false, g_waiting = false;

bool Hidden() {
  std::lock_guard<std::mutex> lock(g_shownLock);
  return g_hidden;
}
void WaitShown() {
  std::unique_lock<std::mutex> lock(g_shownLock);
  g_waiting = true;
  g_shownChanged.notify_all();
  g_shownChanged.wait(lock, [] { return !g_hidden; });
  g_waiting = false;
}
bool SDLCALL OnAppEvent(void*, SDL_Event* e) {
  if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND || e->type == SDL_EVENT_DID_ENTER_BACKGROUND) {
    std::unique_lock<std::mutex> lock(g_shownLock);
    g_hidden = true;
    // Not for ever: there may be no frames now (a level loads).
    if (win32::MainWindow()) g_shownChanged.wait_for(lock, std::chrono::seconds(1), [] { return g_waiting; });
  } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
    std::lock_guard<std::mutex> lock(g_shownLock);
    g_hidden = false;
    g_shownChanged.notify_all();
  }
  return true;
}
#endif

// --- sound --------------------------------------------------------------------------
void (*g_mix)(float* out, int frames) = nullptr;
void SDLCALL OnAudio(void*, SDL_AudioStream* stream, int wanted, int) {
  static std::vector<float> buf;
  const int frames = (wanted + 7) / 8;
  if (frames <= 0) return;
  buf.resize(static_cast<size_t>(frames) * 2);
  g_mix(buf.data(), frames);
  SDL_PutAudioStreamData(stream, buf.data(), frames * 8);
}
int OpenAudio(void (*mix)(float* out, int frames)) {
  g_mix = mix;
  const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, 48000};
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    T3R_LOG("audio: SDL: %s", SDL_GetError());
    return 0;
  }
  SDL_AudioStream* s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &OnAudio, nullptr);
  if (!s || !SDL_ResumeAudioStreamDevice(s)) {
    T3R_LOG("audio: SDL: %s", SDL_GetError());
    return 0;
  }
  T3R_LOG("audio: SDL's %s driver", SDL_GetCurrentAudioDriver());
  return spec.freq;
}

// --- starting -----------------------------------------------------------------------
void ErrorBox(const char* title, const char* text) {
  std::fprintf(stderr, "%s: %s\n", title, text);
  if (!GetEnvironmentVariableA("T3R_NO_DIALOG", nullptr, 0))
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, text, g_window);
}

int CreateSurface(void* instance, void* surface) {
  bool ok = false;
  OnMain([&] {
    ok = SDL_Vulkan_CreateSurface(g_window, static_cast<VkInstance>(instance), nullptr, static_cast<VkSurfaceKHR*>(surface));
    if (!ok) T3R_LOG("window: no Vulkan surface: %s", SDL_GetError());
  });
  return ok ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

void* GameMain(void*) {
  wWinMain(nullptr, nullptr, nullptr, 0);
  ExitProcess(0);
}

bool Writable(const std::string& dir) { return access(dir.c_str(), W_OK | X_OK) == 0; }
bool Exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

bool Copy(const std::string& from, const std::string& to) {
  FILE* in = std::fopen(from.c_str(), "rb");
  if (!in) return false;
  FILE* out = std::fopen(to.c_str(), "wb");
  char buf[4096];
  size_t n;
  while (out && (n = std::fread(buf, 1, sizeof buf, in)) > 0) std::fwrite(buf, 1, n, out);
  std::fclose(in);
  return out && std::fclose(out) == 0;
}

// The folder the program is in (with a '/'): on macOS the one with the app.
std::string ProgramFolder() {
  const char* path = SDL_GetBasePath();
  std::string base = path ? path : "./";
#ifdef SDL_PLATFORM_MACOS
  // SDL's is <folder>/ThiefReshadowed.app/Contents/Resources/.
  if (const size_t inside = base.rfind(".app/Contents/"); inside != std::string::npos)
    base.resize(base.find_last_of('/', inside) + 1);
#endif
  return base;
}

// The game folder: --game-dir, t3r.ini's, the program's folder and those
// above it, then Steam's.
std::string FindGame(const std::string& argument, const std::string& setting, const std::string& base) {
  using t3r::desktop::FindGame;
  if (!argument.empty()) return FindGame(argument);  // named: no other instead
  if (std::string found = FindGame(setting); !found.empty()) return found;
  std::string dir = base;
  for (int i = 0; i < 4 && !dir.empty(); ++i) {
    if (std::string found = FindGame(dir); !found.empty()) return found;
    while (!dir.empty() && dir.back() == '/') dir.pop_back();
    dir.resize(dir.find_last_of('/') == std::string::npos ? 0 : dir.find_last_of('/'));
  }
  if (const char* home = std::getenv("HOME"))
    for (const char* steam : {"/Library/Application Support/Steam", "/.steam/steam", "/.local/share/Steam", "/.var/app/com.valvesoftware.Steam/data/Steam"})
      if (std::string found = FindGame(std::string(home) + steam + "/steamapps/common/Thief Deadly Shadows"); !found.empty())
        return found;
  return {};
}

void Handle(const SDL_Event& e) {
  switch (e.type) {
#ifdef T3R_IOS
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: OnFinger(e.tfinger); break;
#endif
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
      static Uint64 asked = 0;
      // A game that does not answer (a level load, a hang) is ended on the second try.
      if (asked && SDL_GetTicks() - asked > 1000) ExitProcess(0);
      if (!asked) asked = SDL_GetTicks();
      win32::PostClose();
      break;
    }
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: ReadWindowSize(); break;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED: ReadDesktop(); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      g_focused = true;
      win32::PostActivate(true);
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      g_focused = false;
      ReleaseKeys();
#ifdef T3R_IOS
      LetGoOfTouch();
#endif
      win32::PostActivate(false);
      break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: OnKey(e.key); break;
    case SDL_EVENT_TEXT_INPUT: OnText(e.text.text); break;
    case SDL_EVENT_MOUSE_MOTION: OnMotion(e.motion); break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: OnButton(e.button); break;
    case SDL_EVENT_MOUSE_WHEEL:
      if (e.wheel.integer_y) win32::PostWheel(e.wheel.integer_y * WHEEL_DELTA);
      break;
    case SDL_EVENT_GAMEPAD_ADDED: PadAdded(e.gdevice.which); break;
    case SDL_EVENT_GAMEPAD_REMOVED: PadRemoved(e.gdevice.which); break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
#ifdef T3R_IOS
      if (std::abs(static_cast<int>(e.gaxis.value)) > 16000) t3r::touch::RealControllerUsed();
#endif
      t3r::pad::SetAxis(static_cast<int32_t>(e.gaxis.which), e.gaxis.axis, e.gaxis.value);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
#ifdef T3R_IOS
      t3r::touch::RealControllerUsed();
#endif
      t3r::pad::SetButton(static_cast<int32_t>(e.gbutton.which), e.gbutton.button, e.gbutton.down);
      break;
    default: break;
  }
}

int SDLCALL Run(int argc, char** argv) {
  SDL_SetAppMetadata("ThiefReshadowed", nullptr, "org.thiefreshadowed");
  // The host checks itself whether the game has the focus (hle/gamepad.cpp).
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef SDL_PLATFORM_MACOS
  // The app's own MoltenVK, the one render/vulkan/vk.cpp loads.
  SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "@executable_path/../Frameworks/libMoltenVK.dylib");
#endif
#ifdef T3R_IOS
  SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "@executable_path/Frameworks/MoltenVK.framework/MoltenVK");
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
  SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");  // and the edge's first swipe is the game's
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
  SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");  // the game takes text all the time
  SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "playback");
  SDL_AddEventWatch(&OnAppEvent, nullptr);
#endif
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "ThiefReshadowed: no window: %s\n", SDL_GetError());
    return 1;
  }
  if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) std::fprintf(stderr, "ThiefReshadowed: no controllers: %s\n", SDL_GetError());

  // Where the settings and what the game writes are.
  const std::string base = ProgramFolder();
  std::string data = base;
#ifdef T3R_IOS
  if (const char* documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS)) data = documents;
#endif
  if (!Writable(data)) {
    if (char* pref = SDL_GetPrefPath(nullptr, "thiefreshadowed")) {
      data = pref;
      SDL_free(pref);
    }
  }
  const std::string ini = data + "t3r.ini";
  if (!Exists(ini) && !Copy(base + "t3r.ini", ini)) Copy(base + "t3r.ini.default", ini);

  std::string argument;
  std::wstring commandLine = L"ThiefReshadowed --game-dir C:\\T3";
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--game-dir" && i + 1 < argc) {
      argument = argv[++i];
      continue;
    }
    commandLine += L" " + (a.find(' ') != std::string::npos ? L"\"" + Wide(a) + L"\"" : Wide(a));
  }
  win32::SetDataDir(data.c_str());
  win32::SetGameRoot("C:\\T3");
  win32::SetCommandLine(commandLine.c_str());
  t3r::Ini settings;
  settings.SetPath(Wide(ini));
#ifdef T3R_IOS
  const std::string game = t3r::desktop::FindGame(base + "game");
  if (game.empty()) {
    ErrorBox("ThiefReshadowed", "This app was packaged without the game's files.");
    return 1;
  }
#else
  const std::string game = FindGame(argument, Bytes(settings.GetString(L"Game", L"GameDir", L"")), base);
#endif
  if (game.empty()) {
    ErrorBox("ThiefReshadowed", ("Thief: Deadly Shadows was not found" + (argument.empty() ? "" : " in " + argument) +
                                 ".\n\nSet GameDir in " + ini + " to the folder that contains System/T3Main.exe, or pass --game-dir <folder>.").c_str());
    return 1;
  }
  t3r::log::Open(Wide(data + "t3r.log").c_str());  // the host goes on with it
  T3R_LOG("game folder: %s", game.c_str());
  std::string mods = t3r::desktop::FindFolder(data, "mods");
  if (mods.empty()) mods = t3r::desktop::FindFolder(base, "mods");
  if (mods.empty()) mods = data + "mods";
  T3R_LOG("%d game files", t3r::desktop::AddGameFiles(game, mods));

  ReadDesktop();
  const auto number = [&](const wchar_t* key) { return settings.GetInt(L"Graphics", key, 0); };
  const WindowMode mode = ModeFor(number(L"Borderless") != 0, number(L"Windowed") != 0, number(L"CustomWidth"), number(L"CustomHeight"));
  SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (!mode.windowed) flags |= SDL_WINDOW_FULLSCREEN;
  g_window = SDL_CreateWindow("Thief: Deadly Shadows", mode.windowed ? mode.width : g_desktopW,
                              mode.windowed ? mode.height : g_desktopH, flags);
  if (!g_window) {
    ErrorBox("ThiefReshadowed", (std::string("No window with Vulkan: ") + SDL_GetError()).c_str());
    return 1;
  }
  g_mode = mode;
  SDL_SyncWindow(g_window);
#ifdef T3R_IOS
  // The window starts as the phone is held and turns.
  for (int i = 0, w = 0, h = 1; i < 100 && w < h; ++i) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) Handle(e);
    SDL_GetWindowSizeInPixels(g_window, &w, &h);
    if (w < h) SDL_Delay(20);
  }
#endif
  ReadDesktop();
  ReadWindowSize();
  SDL_HideCursor();
  SDL_StartTextInput(g_window);
  win32::SetPlatformText(true);
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(g_window, &w, &h);
  T3R_LOG("window: %s, %dx%d on a %dx%d desktop (SDL's %s driver)", mode.windowed ? "windowed" : "fullscreen", w, h,
          g_desktopW, g_desktopH, SDL_GetCurrentVideoDriver());

  win32::Desktop& d = win32::g_desktop;
  d.openAudio = &OpenAudio;
#ifdef T3R_IOS
  d.hidden = &Hidden;
  d.waitShown = &WaitShown;
#else
  d.makeCursor = &MakeCursor;
  d.destroyCursor = &DestroyPointer;
  d.setCursor = &SetPointer;
  d.movePointer = &MovePointer;
#endif
  d.messageBox = [](const char* title, const char* text) { OnMain([&] { ErrorBox(title, text); }); };
  d.presented = [] { g_gameplay = t3r::hle::GameplayOnScreen(); };
  d.createSurface = &CreateSurface;
  d.surfaceExtensions = [](uint32_t* count) { return SDL_Vulkan_GetInstanceExtensions(count); };
  t3r::pad::g_rumble = &Rumble;
  win32::RegisterDirect3D8();
  win32::RegisterDirectSound();

  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 8u << 20);
  pthread_t thread;
  if (pthread_create(&thread, &attr, &GameMain, nullptr) != 0) return 1;
  pthread_attr_destroy(&attr);

  bool started = false;  // the host has read its settings
  for (;;) {
    SDL_Event e;
    if (SDL_WaitEventTimeout(&e, 5)) {
      do Handle(e);
      while (SDL_PollEvent(&e));
    }
#ifdef T3R_IOS
    PumpTouch();
#endif
    if (!started) started = win32::MainWindow() != nullptr;  // made after that
    if (started) FollowGame();
  }
}

}  // namespace

void t3r::win32::OnExitProcess(unsigned) {}

int DesktopMain(int argc, char** argv) {
#ifdef T3R_IOS
  return SDL_RunApp(argc, argv, &Run, nullptr);  // makes the UIKit application
#else
  return Run(argc, argv);
#endif
}
