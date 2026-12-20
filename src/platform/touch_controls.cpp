// On-screen controls for playing by touch.
//
// They are a controller of their own to the game (platform/pad, read by
// hle/gamepad.cpp), so they play exactly as a gamepad does:
//
//   left of the screen    a stick where the finger lands: move (a light
//                         push walks)
//   right of the screen   drag to look (mouse motion)
//   ATTACK  right trigger (left mouse: hold to aim, release to fire)
//   USE     left trigger (right mouse: use, pick up)
//   JUMP    A (Space)          CROUCH  B (X)          ITEM  Y (use item, I)
//   <WPN WPN>    d-pad up / down (the previous / next weapon)
//   <ITEM ITEM>  d-pad left / right (the previous / next item)
//   HOLSTER R3 (put the weapon away)  WALL  X (flatten against a wall, R)
//   MAP     Back (tap: map, hold: objectives)        PAUSE  Start (Esc)
//   SNEAK   L3 (creep on/off)        LEAN  LB / RB (Q / E)
//
// An Android phone's back button is Esc, as everywhere. They show, and take the
// touches, only in gameplay: in menus, books and maps, loading screens and
// videos a finger is the mouse again (src/android/game.cpp, src/desktop/game.cpp
// for iOS). A real controller, once used, takes over and the controls go away.
// A finger held on a movie for a second skips it (Esc, as on the PC): a ring in
// the corner fills meanwhile, so that a stray touch skips nothing.
//
// They are drawn by the renderer over each frame (win32::SetOverlaySource):
// translucent discs with outlines and labels in a small built-in font.
#include "platform/touch_controls.h"

#include <windows.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

#include "platform/pad/pad.h"
#include "platform/win32/platform.h"

namespace t3r::hle {
bool GameplayOnScreen();
bool MoviePlaying();
}

namespace t3r::touch {
namespace {

using t3r::win32::OverlayVertex;

constexpr int32_t kPad = 0x54434831;  // the controls' device id ("TCH1")
constexpr int32_t kNone = -1;

enum Action { kTrigger, kButton };
struct Control {
  const char* label;
  // Centre from a corner, in screen heights: x from the left (>= 0) or the
  // right (< 0), y from the top (>= 0) or the bottom (< 0).
  float x, y, radius;
  Action action;
  int code;  // SDL_GamepadAxis (a trigger) or SDL_GamepadButton
  bool toggle;  // drawn lit while on (SNEAK)
};

const Control kControls[] = {
    {"ATTACK", -0.17f, -0.20f, 0.110f, kTrigger, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false},
    {"USE", -0.42f, -0.13f, 0.085f, kTrigger, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, false},
    {"JUMP", -0.14f, -0.47f, 0.085f, kButton, SDL_GAMEPAD_BUTTON_SOUTH, false},
    {"CROUCH", -0.38f, -0.38f, 0.085f, kButton, SDL_GAMEPAD_BUTTON_EAST, false},
    {"ITEM", -0.30f, -0.63f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_NORTH, false},
    {"<WPN", -0.66f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_DPAD_UP, false},
    {"WPN>", -0.48f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false},
    {"<ITEM", -0.30f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_DPAD_LEFT, false},
    {"ITEM>", -0.12f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false},
    {"HOLSTER", -0.12f, 0.30f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_RIGHT_STICK, false},
    {"PAUSE", 0.12f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_START, false},
    {"MAP", 0.30f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_BACK, false},
    {"SNEAK", 0.48f, 0.12f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_LEFT_STICK, true},
    {"<LEAN", 0.12f, 0.30f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false},
    {"LEAN>", 0.30f, 0.30f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false},
    {"WALL", 0.48f, 0.30f, 0.070f, kButton, SDL_GAMEPAD_BUTTON_WEST, false},
};
constexpr int kCount = static_cast<int>(sizeof kControls / sizeof kControls[0]);

// The stick: where it rests, its reach and its knob, in screen heights.
constexpr float kStickX = 0.30f, kStickY = -0.30f, kStickRadius = 0.16f, kKnobRadius = 0.065f;
constexpr float kStickZone = 0.42f;  // fingers landing left of this fraction of the width
constexpr float kLookScale = 0.6f;   // mouse counts per screen pixel dragged (at 1080 high)

std::mutex g_lock;
int g_w = 0, g_h = 0;
std::atomic<bool> g_realPad{false};
bool g_playing = false;  // the last frame was gameplay (set as it is drawn, on the game's thread)
bool g_connected = false;
bool g_wasActive = false;

int32_t g_held[kCount];  // the finger on each control, or kNone
bool g_toggled[kCount] = {};
int32_t g_stickFinger = kNone;
float g_stickCx = 0, g_stickCy = 0, g_stickDx = 0, g_stickDy = 0;
int32_t g_lookFinger = kNone;
float g_lookX = 0, g_lookY = 0, g_lookRestX = 0, g_lookRestY = 0;

struct Init {
  Init() { std::fill(std::begin(g_held), std::end(g_held), kNone); }
} g_init;

// Holding to skip a movie.
using Clock = std::chrono::steady_clock;
constexpr auto kSkipHold = std::chrono::milliseconds(1000);
constexpr auto kSkipKeyHeld = std::chrono::milliseconds(100);  // Esc down for a few frames
bool g_skipHeld = false;   // a finger is on the movie
bool g_skipKey = false;    // Esc is down
Clock::time_point g_skipSince, g_skipKeyUp;

void Centre(const Control& c, float* x, float* y) {
  const float h = static_cast<float>(g_h);
  *x = c.x >= 0 ? c.x * h : static_cast<float>(g_w) + c.x * h;
  *y = c.y >= 0 ? c.y * h : h + c.y * h;
}
void StickRest(float* x, float* y) {
  *x = kStickX * static_cast<float>(g_h);
  *y = static_cast<float>(g_h) * (1.f + kStickY);
}

void Connect() {
  if (g_connected) return;
  g_connected = true;
  t3r::pad::Connected(kPad, "Touch controls");
}

void Send(int i, bool down) {
  const Control& c = kControls[i];
  if (c.action == kTrigger)
    t3r::pad::SetAxis(kPad, c.code, down ? 32767 : 0);
  else
    t3r::pad::SetButton(kPad, c.code, down);
  if (down && c.toggle) g_toggled[i] = !g_toggled[i];
}

void SendStick() {
  const float r = kStickRadius * static_cast<float>(g_h);
  float x = g_stickDx / r, y = g_stickDy / r;
  const float m = std::sqrt(x * x + y * y);
  if (m > 1.f) x /= m, y /= m;
  t3r::pad::SetAxis(kPad, SDL_GAMEPAD_AXIS_LEFTX, static_cast<int16_t>(std::lround(x * 32767.f)));
  t3r::pad::SetAxis(kPad, SDL_GAMEPAD_AXIS_LEFTY, static_cast<int16_t>(std::lround(y * 32767.f)));
}

// Under g_lock.
void ReleaseLocked() {
  for (int i = 0; i < kCount; ++i)
    if (g_held[i] != kNone) {
      g_held[i] = kNone;
      Send(i, false);
    }
  if (g_stickFinger != kNone) {
    g_stickFinger = kNone;
    g_stickDx = g_stickDy = 0;
    SendStick();
  }
  g_lookFinger = kNone;
}

bool ActiveLocked() {
  const bool active = g_w > 0 && !g_realPad && g_playing;
  if (!active && g_wasActive) ReleaseLocked();  // a menu came up under the fingers
  g_wasActive = active;
  return active;
}

// --- drawing ------------------------------------------------------------------------------------
// A 5x7 font: rows top to bottom, bit 4 the left column.
const uint8_t* Glyph(char ch) {
  static const uint8_t kLetters[26][7] = {
      {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
      {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E},
      {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
      {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
      {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},
      {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},
      {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},
      {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
      {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
      {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
      {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},
      {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},
      {0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}};
  static const uint8_t kLess[7] = {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02};
  static const uint8_t kGreater[7] = {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08};
  if (ch >= 'A' && ch <= 'Z') return kLetters[ch - 'A'];
  if (ch == '<') return kLess;
  if (ch == '>') return kGreater;
  return nullptr;
}

struct Out {
  OverlayVertex* v;
  size_t max, n = 0;
  void Tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c) {
    if (n + 3 > max) return;
    v[n++] = {x0, y0, c};
    v[n++] = {x1, y1, c};
    v[n++] = {x2, y2, c};
  }
  void Quad(float x0, float y0, float x1, float y1, uint32_t c) {
    Tri(x0, y0, x1, y0, x1, y1, c);
    Tri(x0, y0, x1, y1, x0, y1, c);
  }
  void Disc(float cx, float cy, float r, uint32_t c) {
    constexpr int kSeg = 40;
    for (int i = 0; i < kSeg; ++i) {
      const float a0 = 6.2831853f * static_cast<float>(i) / kSeg, a1 = 6.2831853f * static_cast<float>(i + 1) / kSeg;
      Tri(cx, cy, cx + r * std::cos(a0), cy + r * std::sin(a0), cx + r * std::cos(a1), cy + r * std::sin(a1), c);
    }
  }
  // Clockwise from the top, the fraction `part` of a ring.
  void Arc(float cx, float cy, float r, float width, float part, uint32_t c) {
    constexpr int kSeg = 60;
    const float r0 = r - width, end = 6.2831853f * part;
    for (int i = 0; i < kSeg; ++i) {
      const float a0 = end * static_cast<float>(i) / kSeg - 1.5707963f, a1 = end * static_cast<float>(i + 1) / kSeg - 1.5707963f;
      const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
      Tri(cx + r0 * c0, cy + r0 * s0, cx + r * c0, cy + r * s0, cx + r * c1, cy + r * s1, c);
      Tri(cx + r0 * c0, cy + r0 * s0, cx + r * c1, cy + r * s1, cx + r0 * c1, cy + r0 * s1, c);
    }
  }
  void Ring(float cx, float cy, float r, float width, uint32_t c) {
    constexpr int kSeg = 40;
    const float r0 = r - width;
    for (int i = 0; i < kSeg; ++i) {
      const float a0 = 6.2831853f * static_cast<float>(i) / kSeg, a1 = 6.2831853f * static_cast<float>(i + 1) / kSeg;
      const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
      Tri(cx + r0 * c0, cy + r0 * s0, cx + r * c0, cy + r * s0, cx + r * c1, cy + r * s1, c);
      Tri(cx + r0 * c0, cy + r0 * s0, cx + r * c1, cy + r * s1, cx + r0 * c1, cy + r0 * s1, c);
    }
  }
  // Centred on (cx, cy), pixels of `px` (smaller to fit in `width`); each row's runs of lit pixels as one quad.
  void Text(const char* s, float cx, float cy, float width, float px, uint32_t c) {
    const int len = static_cast<int>(std::strlen(s));
    px = std::min(px, width / static_cast<float>(len * 6 - 1));
    const float x0 = cx - px * static_cast<float>(len * 6 - 1) / 2, y0 = cy - px * 3.5f;
    for (int k = 0; k < len; ++k) {
      const uint8_t* g = Glyph(s[k]);
      if (!g) continue;
      const float gx = x0 + px * static_cast<float>(k * 6);
      for (int row = 0; row < 7; ++row)
        for (int col = 0; col < 5;) {
          if (!(g[row] & (0x10 >> col))) {
            ++col;
            continue;
          }
          int end = col;
          while (end < 5 && (g[row] & (0x10 >> end))) ++end;
          Quad(gx + px * static_cast<float>(col), y0 + px * static_cast<float>(row), gx + px * static_cast<float>(end),
               y0 + px * static_cast<float>(row + 1), c);
          col = end;
        }
    }
  }
};

constexpr uint32_t kFill = 0x50000000, kFillDown = 0x70FFFFFF, kEdge = 0x90FFFFFF, kLabel = 0xD0FFFFFF;

// The skip: Esc once the finger has been held long enough, and the ring that
// fills until then. On the game's thread, as it presents.
size_t DrawSkip(Out& o, bool movie) {
  const auto now = Clock::now();
  if (g_skipKey && now >= g_skipKeyUp) {
    t3r::win32::PostKey(VK_ESCAPE, false);
    g_skipKey = false;
  }
  if (!g_skipHeld || g_w <= 0) return o.n;
  if (!movie) {  // it ended under the finger
    g_skipHeld = false;
    return o.n;
  }
  const float part = std::min(1.f, std::chrono::duration<float>(now - g_skipSince) / kSkipHold);
  if (part >= 1.f) {
    t3r::win32::PostKey(VK_ESCAPE, true);
    g_skipKey = true;
    g_skipKeyUp = now + kSkipKeyHeld;
    g_skipHeld = false;
    return o.n;
  }
  const float h = static_cast<float>(g_h), r = 0.06f * h, edge = std::max(3.f, h * 0.008f);
  const float cx = static_cast<float>(g_w) - 0.11f * h, cy = h - 0.11f * h;
  o.Disc(cx, cy, r, kFill);
  o.Ring(cx, cy, r, std::max(2.f, h * 0.003f), kEdge);
  o.Arc(cx, cy, r, edge, part, kLabel);
  const float px = h * 0.005f, width = px * static_cast<float>(12 * 6 - 1);
  o.Text("HOLD TO SKIP", cx - r - h * 0.03f - width / 2, cy, width, px, kLabel);
  return o.n;
}

size_t Draw(OverlayVertex* v, size_t max) {
  const bool playing = t3r::hle::GameplayOnScreen(), movie = t3r::hle::MoviePlaying();
  std::lock_guard<std::mutex> lock(g_lock);
  g_playing = playing;
  Out o{v, max};
  DrawSkip(o, movie);
  if (!ActiveLocked()) return o.n;
  const float h = static_cast<float>(g_h), edge = std::max(2.f, h * 0.004f);
  for (int i = 0; i < kCount; ++i) {
    const Control& c = kControls[i];
    float x, y;
    Centre(c, &x, &y);
    const float r = c.radius * h;
    const bool lit = g_held[i] != kNone || (c.toggle && g_toggled[i]);
    o.Disc(x, y, r, lit ? kFillDown : kFill);
    o.Ring(x, y, r, edge, kEdge);
    o.Text(c.label, x, y, r * 1.6f, h * 0.0055f, kLabel);
  }
  float sx, sy;
  if (g_stickFinger != kNone) sx = g_stickCx, sy = g_stickCy;
  else StickRest(&sx, &sy);
  const float sr = kStickRadius * h;
  o.Disc(sx, sy, sr, kFill);
  o.Ring(sx, sy, sr, edge, kEdge);
  float kx = g_stickDx, ky = g_stickDy;
  const float m = std::sqrt(kx * kx + ky * ky);
  if (m > sr) kx *= sr / m, ky *= sr / m;
  o.Disc(sx + kx, sy + ky, kKnobRadius * h, g_stickFinger != kNone ? kFillDown : 0x60FFFFFF);
  o.Ring(sx + kx, sy + ky, kKnobRadius * h, edge, kEdge);
  return o.n;
}

struct Register {
  Register() { t3r::win32::SetOverlaySource(&Draw); }
} g_register;

}  // namespace

void SetTouchScreen(int width, int height) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (width == g_w && height == g_h) return;
  ReleaseLocked();
  g_w = width, g_h = height;
}

bool TouchControlsActive() {
  std::lock_guard<std::mutex> lock(g_lock);
  return ActiveLocked();
}

void RealControllerUsed() {
  if (g_realPad.exchange(true)) return;
  std::lock_guard<std::mutex> lock(g_lock);
  ReleaseLocked();
  if (g_connected) {
    t3r::pad::Disconnected(kPad);
    g_connected = false;
  }
}

void TouchControlDown(int32_t id, float x, float y) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (!ActiveLocked()) return;
  Connect();
  // A button: the nearest whose (slightly enlarged) disc holds the finger.
  int best = -1;
  float bestD = 0;
  for (int i = 0; i < kCount; ++i) {
    float cx, cy;
    Centre(kControls[i], &cx, &cy);
    const float d = std::hypot(x - cx, y - cy), reach = kControls[i].radius * static_cast<float>(g_h) * 1.2f;
    if (d <= reach && (best < 0 || d < bestD)) best = i, bestD = d;
  }
  if (best >= 0) {
    if (g_held[best] == kNone) {
      g_held[best] = id;
      Send(best, true);
    }
    return;
  }
  if (x < static_cast<float>(g_w) * kStickZone && g_stickFinger == kNone) {
    g_stickFinger = id;
    g_stickCx = x, g_stickCy = y;  // the stick comes to the finger
    g_stickDx = g_stickDy = 0;
    SendStick();
    return;
  }
  if (g_lookFinger == kNone) {
    g_lookFinger = id;
    g_lookX = x, g_lookY = y;
  }
}

void TouchControlMove(int32_t id, float x, float y) {
  std::lock_guard<std::mutex> lock(g_lock);
  if (!ActiveLocked()) return;
  if (id == g_stickFinger) {
    g_stickDx = x - g_stickCx, g_stickDy = y - g_stickCy;
    SendStick();
  } else if (id == g_lookFinger) {
    const float k = kLookScale * 1080.f / static_cast<float>(std::max(g_h, 1));
    g_lookRestX += (x - g_lookX) * k;
    g_lookRestY += (y - g_lookY) * k;
    g_lookX = x, g_lookY = y;
    const int dx = static_cast<int>(g_lookRestX), dy = static_cast<int>(g_lookRestY);
    g_lookRestX -= static_cast<float>(dx);
    g_lookRestY -= static_cast<float>(dy);
    if (dx || dy) t3r::win32::PostMouseMotion(dx, dy);
  }
}

void TouchControlUp(int32_t id) {
  std::lock_guard<std::mutex> lock(g_lock);
  for (int i = 0; i < kCount; ++i)
    if (g_held[i] == id) {
      g_held[i] = kNone;
      Send(i, false);
    }
  if (id == g_stickFinger) {
    g_stickFinger = kNone;
    g_stickDx = g_stickDy = 0;
    SendStick();
  }
  if (id == g_lookFinger) g_lookFinger = kNone;
}

void TouchControlsRelease() {
  std::lock_guard<std::mutex> lock(g_lock);
  ReleaseLocked();
  g_skipHeld = false;
}

bool SkipHoldDown() {
  if (!t3r::hle::MoviePlaying()) return false;
  std::lock_guard<std::mutex> lock(g_lock);
  if (!g_skipHeld) g_skipSince = Clock::now();
  g_skipHeld = true;
  return true;
}

void SkipHoldUp() {
  std::lock_guard<std::mutex> lock(g_lock);
  g_skipHeld = false;
}

}  // namespace t3r::touch
