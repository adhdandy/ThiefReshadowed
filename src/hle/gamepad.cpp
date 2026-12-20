// Game controllers for the 64-bit host (SDL3).
//
// In play a controller goes to the game's own controller support, left over
// from the Xbox version (joystick.cpp): analogue movement and turning,
// vibration and its bindings. Where the menus show a pointer, it moves that
// instead, from button to button or freely:
//
//   Gameplay                            Menus (pointer shown)
//   Left stick    move (analogue)       Left stick,   to the next button, slot
//                                       D-pad         or arrow that way; moves a slider
//   Right stick   look                  Right stick   move the pointer
//   A             use / pick up         A             click
//   B             wall flattening       B, Start      back (Esc)
//   X             crouch                right click (delete a save)
//   Y             jump / mantle
//   LT / RT       use item / use weapon
//   LB / RB       choose item / weapon (White and Black on the Xbox)
//   D-pad l/r     lean
//   D-pad up/down zoom in / out
//   L3            map (nothing on the Xbox)
//   R3            zoom the bow
//   Start         pause screen
//   Back          first / third person
//
// Android's touch controls are a controller too. Their stick and look area
// go the same way, but their buttons are named after the PC game's actions,
// some of which no controller input has, and are pressed as its keys
// (SendInput, only while the game window is in front), as in menus. Their
// look motion goes to the game's DirectInput mouse reads (dinput.cpp).

#include <windows.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>

#include "common/log.h"
#include "hle/hle.h"
#include "hle/joystick.h"

namespace t3r::hle {
namespace {

// ---------------------------------------------------------------------------
// DirectInput mouse: synthetic motion, taken by the game's reads.
struct Motion {
  uint32_t ofs, data, time, sequence;
};
std::mutex g_motionLock;
std::deque<Motion> g_pending;
uint32_t g_sequence = 0x40000000;
constexpr uint32_t kOfsX = 0, kOfsY = 4;  // DIMOFS_X / DIMOFS_Y

void QueueMotion(int dx, int dy) {
  if (!dx && !dy) return;
  std::lock_guard<std::mutex> lock(g_motionLock);
  if (g_pending.size() >= 64) return;  // the game stopped reading (paused): dropped
  const uint32_t now = GetTickCount();
  if (dx) g_pending.push_back({kOfsX, static_cast<uint32_t>(dx), now, g_sequence++});
  if (dy) g_pending.push_back({kOfsY, static_cast<uint32_t>(dy), now, g_sequence++});
}
// ---------------------------------------------------------------------------
// Synthetic keys and mouse buttons.

enum Out : int {
  kW, kA, kS, kD, kShift, kCtrl, kSpace, kX, kR, kI, kQ, kE, kLeftBracket, kRightBracket, kEquals,
  kEscape, kM, kO, kMouseLeft, kMouseRight, kOutCount
};

constexpr WORD kVk[kOutCount] = {
    'W', 'A', 'S', 'D', VK_SHIFT, VK_CONTROL, VK_SPACE, 'X', 'R', 'I', 'Q', 'E',
    VK_OEM_4, VK_OEM_6, VK_OEM_PLUS, VK_ESCAPE, 'M', 'O', 0, 0};

bool g_held[kOutCount] = {};

void SendKey(WORD vk, bool down) {
  INPUT in{};
  in.type = INPUT_KEYBOARD;
  in.ki.wVk = vk;
  in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
  in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
  SendInput(1, &in, sizeof(in));
}

void SendMouseButton(Out o, bool down) {
  INPUT in{};
  in.type = INPUT_MOUSE;
  if (o == kMouseLeft)
    in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
  else
    in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
  SendInput(1, &in, sizeof(in));
}

void SendWheel(int notches) {
  INPUT in{};
  in.type = INPUT_MOUSE;
  in.mi.dwFlags = MOUSEEVENTF_WHEEL;
  in.mi.mouseData = static_cast<DWORD>(notches * WHEEL_DELTA);
  SendInput(1, &in, sizeof(in));
}

// Brings the synthetic keys/buttons to `want`, sending only the changes.
void Apply(const bool (&want)[kOutCount]) {
  for (int i = 0; i < kOutCount; ++i) {
    if (want[i] == g_held[i]) continue;
    g_held[i] = want[i];
    if (i == kMouseLeft || i == kMouseRight)
      SendMouseButton(static_cast<Out>(i), want[i]);
    else
      SendKey(kVk[i], want[i]);
  }
}

void ReleaseAll() {
  const bool none[kOutCount] = {};
  Apply(none);
}

// ---------------------------------------------------------------------------
// Controller state.

SDL_Gamepad* g_pad = nullptr;
bool g_sdlReady = false;
bool g_sdlFailed = false;
LARGE_INTEGER g_freq{}, g_last{};

bool g_creep = false;           // L3 toggle
bool g_prevL3 = false, g_prevUp = false, g_prevDown = false;
double g_backDownAt = -1;       // Back press time (tap = map, hold = objectives)
bool g_backHoldSent = false;
double g_now = 0;

constexpr float kStickDeadzone = 0.20f;
constexpr float kTriggerOn = 0.35f;
constexpr float kLookSpeed = 1500.f;  // mouse counts per second at full deflection
constexpr float kPointerSpeed = 0.75f;  // back-buffer heights per second at full deflection
constexpr double kBackHold = 0.45;    // seconds
constexpr float kStepOn = 0.6f, kStepOff = 0.4f;  // the stick's tilt that steps through a menu, and that ends it
constexpr double kStepDelay = 0.45, kStepRepeat = 0.15;  // seconds

float Axis(SDL_GamepadAxis a) {
  return g_pad ? static_cast<float>(SDL_GetGamepadAxis(g_pad, a)) / 32767.f : 0.f;
}

// A button held while a menu opens or closes does nothing more until it is
// let go: the press that opened it must not also close it.
enum class Mode { kNone, kMenus, kPlay };
Mode g_mode = Mode::kNone;
bool g_spent[SDL_GAMEPAD_BUTTON_COUNT] = {};
void SetMode(Mode mode) {
  for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i) {
    const bool down = g_pad && SDL_GetGamepadButton(g_pad, static_cast<SDL_GamepadButton>(i));
    g_spent[i] = down && (g_spent[i] || mode != g_mode);
  }
  g_mode = mode;
}
bool Button(SDL_GamepadButton b) { return g_pad && !g_spent[b] && SDL_GetGamepadButton(g_pad, b); }

// The controller as the game's own support reads it, and the vibration it
// asked for.
std::mutex g_stateLock;
PadState g_state;
float g_rumble[2] = {};
bool g_rumbleSent = false;
double g_rumbleAt = 0;
DWORD g_readAt = 0;  // when the game last read the controller

void Rumble(bool play) {
  float low, high;
  {
    std::lock_guard<std::mutex> lock(g_stateLock);
    // A paused game stops reading: the motors stop with it.
    const bool on = play && GetTickCount() - g_readAt < 300;
    low = on ? g_rumble[0] : 0.f, high = on ? g_rumble[1] : 0.f;
  }
  const bool any = low > 0 || high > 0;
  if (!any && !g_rumbleSent) return;
  static float sentLow = 0, sentHigh = 0;
  if (any && g_rumbleSent && low == sentLow && high == sentHigh && g_now - g_rumbleAt < 0.2) return;
  const auto level = [](float v) { return static_cast<uint16_t>(std::clamp(v, 0.f, 1.f) * 65535.f); };
  SDL_RumbleGamepad(g_pad, level(low), level(high), any ? 400 : 0);  // renewed while it lasts
  g_rumbleSent = any, g_rumbleAt = g_now;
  sentLow = low, sentHigh = high;
}

// Radial dead zone, rescaled to 0..1, then a response curve.
void Stick(SDL_GamepadAxis ax, SDL_GamepadAxis ay, float curve, float* x, float* y) {
  float sx = Axis(ax), sy = Axis(ay);
  float mag = std::sqrt(sx * sx + sy * sy);
  if (mag < kStickDeadzone) {
    *x = *y = 0;
    return;
  }
  const float scaled = std::min(1.f, (mag - kStickDeadzone) / (1.f - kStickDeadzone));
  const float k = std::pow(scaled, curve) / mag;
  *x = sx * k;
  *y = sy * k;
}

bool InitSdl() {
  if (g_sdlReady) return true;
  if (g_sdlFailed) return false;
  // No SDL window: the game window's focus is checked here instead.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  if (!SDL_Init(SDL_INIT_GAMEPAD)) {
    g_sdlFailed = true;
    T3R_LOG("gamepad: SDL_Init failed: %s", SDL_GetError());
    return false;
  }
  g_sdlReady = true;
  QueryPerformanceFrequency(&g_freq);
  QueryPerformanceCounter(&g_last);
  T3R_LOG("gamepad: SDL %d.%d.%d ready", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()),
          SDL_VERSIONNUM_MINOR(SDL_GetVersion()), SDL_VERSIONNUM_MICRO(SDL_GetVersion()));
  return true;
}

void PumpEvents() {
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    if (e.type == SDL_EVENT_GAMEPAD_ADDED && !g_pad) {
      g_pad = SDL_OpenGamepad(e.gdevice.which);
      if (g_pad) T3R_LOG("gamepad: connected \"%s\"", SDL_GetGamepadName(g_pad));
    } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED && g_pad &&
               SDL_GetGamepadID(g_pad) == e.gdevice.which) {
      T3R_LOG("gamepad: disconnected");
      SDL_CloseGamepad(g_pad);
      g_pad = nullptr;
      ReleaseAll();
      // Another controller may still be connected.
      int n = 0;
      if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
        if (n > 0) g_pad = SDL_OpenGamepad(ids[0]);
        SDL_free(ids);
      }
    }
  }
}

void Menus(float dt, bool (&want)[kOutCount]) {
  // Speed relative to the screen height, so it feels the same at any resolution.
  float rx, ry;
  Stick(SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, 2.f, &rx, &ry);
  if (rx || ry) MoveMenuPointer(rx * kPointerSpeed * dt, ry * kPointerSpeed * dt);

  // One step per press, repeated while held. Not under a held button: the
  // press would end on something else.
  static int heldX = 0, heldY = 0;
  static double nextStep = 0;
  int dx = Button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT) - Button(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
  int dy = Button(SDL_GAMEPAD_BUTTON_DPAD_DOWN) - Button(SDL_GAMEPAD_BUTTON_DPAD_UP);
  const float lx = Axis(SDL_GAMEPAD_AXIS_LEFTX), ly = Axis(SDL_GAMEPAD_AXIS_LEFTY);
  const float tilt = heldX || heldY ? kStepOff : kStepOn;
  if (!dx && !dy && std::max(std::abs(lx), std::abs(ly)) > tilt) {
    if (std::abs(lx) > std::abs(ly)) dx = lx > 0 ? 1 : -1;
    else dy = ly > 0 ? 1 : -1;
  }
  if (dy) dx = 0;
  const bool pressed = dx != heldX || dy != heldY;
  if ((dx || dy) && (pressed || g_now >= nextStep) && !Button(SDL_GAMEPAD_BUTTON_SOUTH)) {
    if (!StepMenuPointer(dx, dy, !pressed) && dy) SendWheel(-dy);  // past the end of a list: scrolled
    nextStep = g_now + (pressed ? kStepDelay : kStepRepeat);
  }
  heldX = dx, heldY = dy;

  want[kMouseLeft] = Button(SDL_GAMEPAD_BUTTON_SOUTH);
  want[kMouseRight] = Button(SDL_GAMEPAD_BUTTON_WEST);
  want[kEscape] = Button(SDL_GAMEPAD_BUTTON_EAST) || Button(SDL_GAMEPAD_BUTTON_START);
}

// What the game's controller support reads. The sticks are as they are: the
// game applies its dead zone.
void Sticks(PadState* s) {
  s->leftX = Axis(SDL_GAMEPAD_AXIS_LEFTX), s->leftY = Axis(SDL_GAMEPAD_AXIS_LEFTY);
  s->rightX = Axis(SDL_GAMEPAD_AXIS_RIGHTX), s->rightY = Axis(SDL_GAMEPAD_AXIS_RIGHTY);
}
void Controller(PadState* s) {
  Sticks(s);
  s->up = Button(SDL_GAMEPAD_BUTTON_DPAD_UP), s->down = Button(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
  s->left = Button(SDL_GAMEPAD_BUTTON_DPAD_LEFT), s->right = Button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
  const bool buttons[PadState::kButtons] = {
      Button(SDL_GAMEPAD_BUTTON_SOUTH), Button(SDL_GAMEPAD_BUTTON_EAST),
      Button(SDL_GAMEPAD_BUTTON_WEST), Button(SDL_GAMEPAD_BUTTON_NORTH),
      Button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), Button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER),
      Axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > kTriggerOn, Axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > kTriggerOn,
      Button(SDL_GAMEPAD_BUTTON_START), Button(SDL_GAMEPAD_BUTTON_BACK),
      Button(SDL_GAMEPAD_BUTTON_LEFT_STICK), Button(SDL_GAMEPAD_BUTTON_RIGHT_STICK)};
  std::memcpy(s->button, buttons, sizeof(buttons));
}

// The touch controls: the stick to the game's support, the rest as keys.
bool Touch() { return g_pad && std::strcmp(SDL_GetGamepadName(g_pad), "Touch controls") == 0; }
void TouchPlay(float dt, PadState* s, bool (&want)[kOutCount]) {
  s->leftX = Axis(SDL_GAMEPAD_AXIS_LEFTX), s->leftY = Axis(SDL_GAMEPAD_AXIS_LEFTY);
  const bool l3 = Button(SDL_GAMEPAD_BUTTON_LEFT_STICK);
  if (l3 && !g_prevL3) g_creep = !g_creep;
  g_prevL3 = l3;
  want[kCtrl] = g_creep && std::hypot(s->leftX, s->leftY) > kStickDeadzone;

  // Look: mouse motion from the right stick.
  float lx, ly;
  Stick(SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY, 2.f, &lx, &ly);
  static float fx = 0, fy = 0;
  fx += lx * kLookSpeed * dt;
  fy += ly * kLookSpeed * dt;
  const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
  fx -= static_cast<float>(ix);
  fy -= static_cast<float>(iy);
  QueueMotion(ix, iy);

  want[kMouseLeft] = Axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > kTriggerOn;
  want[kMouseRight] = Axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > kTriggerOn;
  want[kSpace] = Button(SDL_GAMEPAD_BUTTON_SOUTH);
  want[kX] = Button(SDL_GAMEPAD_BUTTON_EAST);
  want[kR] = Button(SDL_GAMEPAD_BUTTON_WEST);
  want[kI] = Button(SDL_GAMEPAD_BUTTON_NORTH);
  want[kQ] = Button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
  want[kE] = Button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
  want[kLeftBracket] = Button(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
  want[kRightBracket] = Button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
  want[kEquals] = Button(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
  want[kEscape] = Button(SDL_GAMEPAD_BUTTON_START);

  // Weapons: one wheel notch per d-pad press.
  const bool up = Button(SDL_GAMEPAD_BUTTON_DPAD_UP), down = Button(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
  if (up && !g_prevUp) SendWheel(1);
  if (down && !g_prevDown) SendWheel(-1);
  g_prevUp = up;
  g_prevDown = down;

  // Back: tap = map (M), hold = objectives (O).
  const bool back = Button(SDL_GAMEPAD_BUTTON_BACK);
  if (back && g_backDownAt < 0) {
    g_backDownAt = g_now;
    g_backHoldSent = false;
  }
  if (back && !g_backHoldSent && g_now - g_backDownAt >= kBackHold) g_backHoldSent = true;
  want[kO] = back && g_backHoldSent;
  static int mapPulse = 0;  // M is pressed for one frame after a short tap
  if (!back && g_backDownAt >= 0) {
    if (!g_backHoldSent) mapPulse = 2;
    g_backDownAt = -1;
  }
  want[kM] = mapPulse > 0;
  if (mapPulse > 0) --mapPulse;
}

}  // namespace

void PadTick() {
  if (!InitSdl()) return;
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  const float dt =
      std::min(0.1f, static_cast<float>(now.QuadPart - g_last.QuadPart) / static_cast<float>(g_freq.QuadPart));
  g_last = now;
  g_now = static_cast<double>(now.QuadPart) / static_cast<double>(g_freq.QuadPart);

  PumpEvents();
  bool want[kOutCount] = {};
  PadState state;
  const bool active = g_pad && GameWindowActive(), menus = active && MenuCursorVisible();
  SetMode(!active ? Mode::kNone : menus ? Mode::kMenus : Mode::kPlay);
  if (menus)
    Menus(dt, want);
  else if (active && Touch())
    TouchPlay(dt, &state, want);
  else if (active)
    Controller(&state);
  Apply(want);  // releases everything when inactive or disconnected
  {
    std::lock_guard<std::mutex> lock(g_stateLock);
    g_state = state;
  }
  if (g_pad) Rumble(active);
}

void PadShutdown() {
  ReleaseAll();
  {
    std::lock_guard<std::mutex> lock(g_stateLock);
    g_state = PadState{};
    g_rumble[0] = g_rumble[1] = 0;
  }
  if (g_pad) SDL_RumbleGamepad(g_pad, 0, 0, 0);
  g_rumbleSent = false;
  if (g_pad) SDL_CloseGamepad(g_pad);
  g_pad = nullptr;
  if (g_sdlReady) SDL_Quit();
  g_sdlReady = false;
}

void ReadPadState(PadState* state) {
  std::lock_guard<std::mutex> lock(g_stateLock);
  g_readAt = GetTickCount();
  *state = g_state;
}

void SetPadRumble(int motor, float strength) {
  std::lock_guard<std::mutex> lock(g_stateLock);
  g_rumble[motor & 1] = strength;
}

bool TakePadMotion(uint32_t* ofs, uint32_t* data, uint32_t* time, uint32_t* sequence) {
  std::lock_guard<std::mutex> lock(g_motionLock);
  if (g_pending.empty()) return false;
  const Motion m = g_pending.front();
  g_pending.pop_front();
  *ofs = m.ofs, *data = m.data, *time = m.time, *sequence = m.sequence;
  return true;
}

}  // namespace t3r::hle
