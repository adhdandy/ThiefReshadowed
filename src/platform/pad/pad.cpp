// Game controllers from the platform, behind the part of SDL3's gamepad API
// that hle/gamepad.cpp uses (SDL3/SDL.h in this folder).
#include "platform/pad/pad.h"

#include <SDL3/SDL.h>

#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>

namespace {

struct Pad {
  std::string name;
  int16_t axes[SDL_GAMEPAD_AXIS_COUNT] = {};
  bool buttons[SDL_GAMEPAD_BUTTON_COUNT] = {};
};
std::mutex g_lock;
std::map<int32_t, Pad> g_pads;  // by device id
std::deque<SDL_Event> g_events;

SDL_JoystickID Id(int32_t device) { return static_cast<SDL_JoystickID>(device); }
Pad* Find(SDL_Gamepad* p) {
  auto it = g_pads.find(static_cast<int32_t>(reinterpret_cast<intptr_t>(p)));
  return it == g_pads.end() ? nullptr : &it->second;
}
void Event(uint32_t type, int32_t device) {
  SDL_Event e{};
  e.gdevice.type = type;
  e.gdevice.which = Id(device);
  g_events.push_back(e);
}

}  // namespace

namespace t3r::pad {
void (*g_rumble)(int32_t, uint16_t, uint16_t, uint32_t) = nullptr;
void Connected(int32_t device, const char* name) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (g_pads.count(device)) return;
  g_pads[device].name = name ? name : "Controller";
  Event(SDL_EVENT_GAMEPAD_ADDED, device);
}
void Disconnected(int32_t device) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (!g_pads.erase(device)) return;
  Event(SDL_EVENT_GAMEPAD_REMOVED, device);
}
void SetAxis(int32_t device, int axis, int16_t value) {
  std::lock_guard<std::mutex> lock(g_lock);
  auto it = g_pads.find(device);
  if (it != g_pads.end() && axis >= 0 && axis < SDL_GAMEPAD_AXIS_COUNT) it->second.axes[axis] = value;
}
void SetButton(int32_t device, int button, bool down) {
  std::lock_guard<std::mutex> lock(g_lock);
  auto it = g_pads.find(device);
  if (it != g_pads.end() && button >= 0 && button < SDL_GAMEPAD_BUTTON_COUNT) it->second.buttons[button] = down;
}
}  // namespace t3r::pad

// A gamepad handle is its device id (never 0: Android's ids are positive).
// As SDL does, a (re)start announces the controllers already connected: the
// game shuts its controller support down and starts it again around loads.
bool SDL_Init(SDL_InitFlags) {
  std::lock_guard<std::mutex> lock(g_lock);
  g_events.clear();
  for (auto& [id, pad] : g_pads) Event(SDL_EVENT_GAMEPAD_ADDED, id);
  return true;
}
void SDL_Quit() {
  std::lock_guard<std::mutex> lock(g_lock);
  g_events.clear();
}
bool SDL_SetHint(const char*, const char*) { return true; }
const char* SDL_GetError() { return ""; }
int SDL_GetVersion() { return 3000000; }
bool SDL_PollEvent(SDL_Event* e) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (g_events.empty()) return false;
  *e = g_events.front();
  g_events.pop_front();
  return true;
}
SDL_Gamepad* SDL_OpenGamepad(SDL_JoystickID id) {
  std::lock_guard<std::mutex> lock(g_lock);
  return g_pads.count(static_cast<int32_t>(id)) ? reinterpret_cast<SDL_Gamepad*>(static_cast<intptr_t>(id)) : nullptr;
}
void SDL_CloseGamepad(SDL_Gamepad*) {}
const char* SDL_GetGamepadName(SDL_Gamepad* p) {
  std::lock_guard<std::mutex> lock(g_lock);
  static std::string name;
  Pad* pad = Find(p);
  name = pad ? pad->name : "";
  return name.c_str();
}
SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad* p) { return static_cast<SDL_JoystickID>(reinterpret_cast<intptr_t>(p)); }
SDL_JoystickID* SDL_GetGamepads(int* count) {
  std::lock_guard<std::mutex> lock(g_lock);
  auto* ids = static_cast<SDL_JoystickID*>(std::calloc(g_pads.size() + 1, sizeof(SDL_JoystickID)));
  int n = 0;
  for (auto& [id, pad] : g_pads) ids[n++] = Id(id);
  if (count) *count = n;
  return ids;
}
int16_t SDL_GetGamepadAxis(SDL_Gamepad* p, SDL_GamepadAxis axis) {
  std::lock_guard<std::mutex> lock(g_lock);
  Pad* pad = Find(p);
  return pad && axis >= 0 && axis < SDL_GAMEPAD_AXIS_COUNT ? pad->axes[axis] : 0;
}
bool SDL_GetGamepadButton(SDL_Gamepad* p, SDL_GamepadButton button) {
  std::lock_guard<std::mutex> lock(g_lock);
  Pad* pad = Find(p);
  return pad && button >= 0 && button < SDL_GAMEPAD_BUTTON_COUNT && pad->buttons[button];
}
bool SDL_RumbleGamepad(SDL_Gamepad* p, uint16_t low, uint16_t high, uint32_t ms) {
  if (!p || !t3r::pad::g_rumble) return false;
  t3r::pad::g_rumble(static_cast<int32_t>(reinterpret_cast<intptr_t>(p)), low, high, ms);
  return true;
}
void SDL_free(void* p) { std::free(p); }
