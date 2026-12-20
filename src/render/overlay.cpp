// Performance overlay: frames per second, frame time and a graph of the
// last 240 frame times, drawn natively over the finished frame (portable).
//
// Toggled by the host (F11 on Windows, see fix_window.cpp); off at start.
// Frame times are taken at every Present, shown or not, so the graph is
// full as soon as it is turned on.
//
// It runs from the engine's frame end, just before EndScene (a patch at
// 0x10C8378D in config/recomp.toml), and draws untextured coloured quads in
// screen space. Shaders and texture stages go through the state cache's own
// setters, so the cache stays true; the render states it changes are read
// back and restored.

#include "render/overlay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <vector>

#include "render/device.h"
#include "render/flesh/guest.h"
#include "runtime/recomp.h"

namespace t3r::overlay {
namespace {
using namespace t3r::flesh;
namespace r = t3r::render;
using Clock = std::chrono::steady_clock;

std::atomic<bool> g_shown{false};

constexpr int kHistory = 240;
float g_ms[kHistory] = {};  // frame times, ring
int g_next = 0, g_count = 0;
Clock::time_point g_last{};
// The numbers shown, refreshed twice a second so they can be read.
Clock::time_point g_shownAt{};
float g_fps = 0, g_avgMs = 0, g_maxMs = 0;
int g_framesSince = 0;
float g_msSince = 0, g_maxSince = 0;

void Measure() {
  const Clock::time_point now = Clock::now();
  if (g_last != Clock::time_point{}) {
    const float ms = std::chrono::duration<float, std::milli>(now - g_last).count();
    g_ms[g_next] = ms;
    g_next = (g_next + 1) % kHistory;
    g_count = std::min(g_count + 1, kHistory);
    ++g_framesSince;
    g_msSince += ms;
    g_maxSince = std::max(g_maxSince, ms);
  } else {
    g_shownAt = now;
  }
  g_last = now;
  const float since = std::chrono::duration<float>(now - g_shownAt).count();
  if (since >= 0.5f && g_framesSince) {
    g_fps = g_framesSince / since;
    g_avgMs = g_msSince / g_framesSince;
    g_maxMs = g_maxSince;
    g_framesSince = 0;
    g_msSince = g_maxSince = 0;
    g_shownAt = now;
  }
}

// Screen-space vertex (D3DFVF_XYZRHW | D3DFVF_DIFFUSE).
struct Vertex {
  float x, y, z, rhw;
  uint32_t color;  // ARGB
};
constexpr uint32_t kFvf = 0x004u | 0x040u;
std::vector<Vertex> g_verts;

void Quad(float x0, float y0, float x1, float y1, uint32_t color) {
  const Vertex a{x0, y0, 0, 1, color}, b{x1, y0, 0, 1, color}, c{x0, y1, 0, 1, color},
      d{x1, y1, 0, 1, color};
  g_verts.insert(g_verts.end(), {a, b, c, c, b, d});
}

// A 3x5 pixel font, rows top to bottom, bit 2 the left column.
struct Glyph {
  char ch;
  uint8_t rows[5];
};
constexpr Glyph kFont[] = {
    {'0', {7, 5, 5, 5, 7}}, {'1', {2, 6, 2, 2, 7}}, {'2', {7, 1, 7, 4, 7}}, {'3', {7, 1, 7, 1, 7}},
    {'4', {5, 5, 7, 1, 1}}, {'5', {7, 4, 7, 1, 7}}, {'6', {7, 4, 7, 5, 7}}, {'7', {7, 1, 1, 1, 1}},
    {'8', {7, 5, 7, 5, 7}}, {'9', {7, 5, 7, 1, 7}}, {'.', {0, 0, 0, 0, 2}}, {'F', {7, 4, 6, 4, 4}},
    {'P', {7, 5, 7, 4, 4}}, {'S', {7, 4, 7, 1, 7}}, {'M', {5, 7, 7, 5, 5}}, {'A', {2, 5, 7, 5, 5}},
    {'X', {5, 5, 2, 5, 5}},
};
constexpr float kPixel = 2;                  // font scale
constexpr float kAdvance = 4 * kPixel;       // glyph plus a column of space

void Text(float x, float y, const char* s, uint32_t color) {
  for (; *s; ++s, x += kAdvance) {
    for (const Glyph& g : kFont) {
      if (g.ch != *s) continue;
      for (int row = 0; row < 5; ++row)
        for (int col = 0; col < 3; ++col)
          if (g.rows[row] & (4 >> col))
            Quad(x + col * kPixel, y + row * kPixel, x + (col + 1) * kPixel, y + (row + 1) * kPixel,
                 color);
    }
  }
}

uint32_t BarColor(float ms) {
  if (ms <= 1000.0f / 60) return 0xE040D060u;   // green: 60 fps or better
  if (ms <= 1000.0f / 30) return 0xE0E0C040u;   // yellow: 30 to 60
  return 0xE0E04040u;                           // red: below 30
}

void Build(float left, float top) {
  constexpr float kPad = 6, kGraphH = 64, kTextH = 5 * kPixel;
  constexpr float kWidth = kHistory + 2 * kPad;
  constexpr float kHeight = kPad + kTextH + kPad + kGraphH + kPad;
  g_verts.clear();
  // Graph top: the first of 10, 20, 40, 80, 160 ms above the slowest frame
  // shown, so steady high frame rates still show their variation.
  float slowest = 0;
  for (int i = 0; i < g_count; ++i) slowest = std::max(slowest, g_ms[i]);
  float scaleMs = 10;
  while (scaleMs < 160 && slowest > scaleMs) scaleMs *= 2;
  Quad(left, top, left + kWidth, top + kHeight, 0xA0000000u);

  char line[64];
  std::snprintf(line, sizeof line, "%.0f FPS  %.2f MS  MAX %.1f", g_fps, g_avgMs, g_maxMs);
  Text(left + kPad, top + kPad, line, 0xFFFFFFFFu);

  const float base = top + kHeight - kPad;  // graph bottom
  const float gx = left + kPad;
  Quad(gx, base - kGraphH, gx + kHistory, base, 0x40FFFFFFu);
  std::snprintf(line, sizeof line, "%.0f", scaleMs);
  Text(gx + 2, base - kGraphH + 2, line, 0xC0FFFFFFu);
  // Bars, oldest on the left.
  for (int i = 0; i < g_count; ++i) {
    const float ms = g_ms[(g_next - g_count + i + kHistory) % kHistory];
    const float h = std::min(ms / scaleMs, 1.0f) * kGraphH;
    const float x = gx + (kHistory - g_count + i);
    Quad(x, base - h, x + 1, base, BarColor(ms));
  }
  // 60 fps line (16.7 ms), when on the scale.
  if (scaleMs > 1000.0f / 60) {
    const float y60 = base - kGraphH * (1000.0f / 60) / scaleMs;
    Quad(gx, y60, gx + kHistory, y60 + 1, 0xC0FFFFFFu);
  }
}

// D3DRS_* the overlay sets, and its values.
struct State {
  uint32_t state, value;
};
constexpr State kStates[] = {
    {7, 0},     // ZENABLE
    {14, 0},    // ZWRITEENABLE
    {15, 0},    // ALPHATESTENABLE
    {19, 5},    // SRCBLEND: SRCALPHA
    {20, 6},    // DESTBLEND: INVSRCALPHA
    {22, 1},    // CULLMODE: NONE
    {27, 1},    // ALPHABLENDENABLE
    {28, 0},    // FOGENABLE
    {52, 0},    // STENCILENABLE
    {137, 0},   // LIGHTING
    {168, 0xF}, // COLORWRITEENABLE
};

// RenderState (the state cache) setters, and its stream fields.
constexpr uint32_t kSetVertexShader = 0x109373D0u, kSetPixelShader = 0x10937400u,
                   kResetStage = 0x10936BF0u;
constexpr uint32_t kCacheStream = 0x0C, kCacheStride = 0x10;

void Draw(Ctx* c) {
  uint32_t vx, vy, vw, vh;
  r::GetViewport(&vx, &vy, &vw, &vh);
  if (vw < 300 || vh < 120) return;
  Build(static_cast<float>(vx + 8), static_cast<float>(vy + 8));

  const uint32_t cache = R32(kRenderState);
  c->ecx = cache;
  Call(c, kSetVertexShader, kFvf);
  c->ecx = cache;
  Call(c, kSetPixelShader, 0u);
  c->ecx = cache;
  Call(c, kResetStage, 0u);  // no texture, stage 0 off: the vertex colour

  uint32_t saved[std::size(kStates)];
  for (size_t i = 0; i < std::size(kStates); ++i) {
    saved[i] = r::GetRenderState(kStates[i].state);
    r::SetRenderState(kStates[i].state, kStates[i].value);
  }
  r::DrawUP(r::kTriangleList, static_cast<uint32_t>(g_verts.size() / 3), g_verts.data(),
            sizeof(Vertex));
  for (size_t i = 0; i < std::size(kStates); ++i) r::SetRenderState(kStates[i].state, saved[i]);

  // DrawPrimitiveUP leaves stream 0 unset: the cache must set it again.
  W32(cache + kCacheStream, 0u);
  W32(cache + kCacheStride, 0u);
}
}  // namespace

void Toggle() { g_shown = !g_shown; }
void FramePresented() { Measure(); }

}  // namespace t3r::overlay

// From the engine's frame end, before EndScene (config/recomp.toml).
// Keeps the registers recompiled code may still hold.
extern "C" void t3r_overlay_frame_end(Ctx* c) {
  if (!t3r::overlay::g_shown || !R32(t3r::flesh::kRenderState)) return;
  const uint32_t eax = c->eax, ecx = c->ecx, edx = c->edx;
  t3r::overlay::Draw(c);
  c->eax = eax, c->ecx = ecx, c->edx = edx;
}
