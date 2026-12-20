// The player camera's field of view: one for first person, one for third
// (t3r.ini [Graphics], the options screen's rows).
//
// The camera object's tick (0x10AC2D30) stores the horizontal FOV at +0x44:
// the player's FOV property (85 degrees), or while the bow or the mechanical
// eye zooms, its own value on the way to the zoom's. Everything drawn and
// culled uses +0x44. The host widens or narrows what is stored there, by the
// ratio of the tangents, so a zoom magnifies as much as it did. The zoom
// starts from +0x44 (0x10AC1512) and has to get the game's value.
#include <cmath>
#include <cstring>

#include "hle/hle.h"

namespace t3r::hle {
namespace {

constexpr uint32_t kFov = 0x44;
constexpr float kDegrees = 3.14159265f / 180;
constexpr float kEase = 12;  // per second: most of a change of view in 0.2 s

struct State {
  uint32_t camera = 0;
  float game = 0, shown = 0;  // the last FOV: the game's, and as stored
  float scale = 1;            // of the tangent of half the FOV
  float normal = 85;          // the game's, without a zoom
} g;

enum class View { kFirst, kThird, kFixed };

uint32_t CallThis(uint32_t fn, uint32_t self) {
  Ctx* c = Current();
  const Ctx saved = *c;
  c->ecx = self;
  const uint32_t r = CallGuest(fn, {});
  *c = saved;
  return r;
}
uint32_t CallVirtual(uint32_t self, uint32_t slot) { return CallThis(R32(R32(self) + slot), self); }

// By the camera mode in effect (System\T3Camera.ini): first person is what
// the engine takes for it (0x10A39A00: no distance, turns with the actor),
// so the bow's and the lock pick's cameras are too.
View ViewOf(uint32_t camera) {
  constexpr uint32_t kAbsolute = 2;  // the mode of fixed cameras
  const uint32_t handler = CallVirtual(camera, 0x30);
  const uint32_t mode = handler ? CallVirtual(handler, 4) : 0;
  const uint32_t values = mode ? CallVirtual(mode, 0x10) : 0;
  if (!values || R32(values + 4) == kAbsolute) return View::kFixed;
  return RF32(values + 0x30) == 0 && R32(values + 0xC) == 3 ? View::kFirst : View::kThird;
}

float HalfTan(float degrees) { return std::tan(degrees * 0.5f * kDegrees); }

}  // namespace

int GameFov() { return static_cast<int>(std::lround(g.normal)); }

}  // namespace t3r::hle

using namespace t3r::hle;

extern "C" {

// The tick's FOV (0x10AC2E38): `fov` is the game's, `normal` without a zoom.
double t3r_camera_fov(uint32_t camera, double fov, float normal, uint32_t dt_bits) {
  const auto game = static_cast<float>(fov);
  float dt;
  std::memcpy(&dt, &dt_bits, 4);
  const View view = ViewOf(camera);
  const bool known = normal > 1 && normal < 179 && game > 0 && game < 179;
  if (known) g.normal = normal;
  const int wanted = view == View::kFirst ? Display().firstPersonFov : view == View::kThird ? Display().thirdPersonFov : 0;
  const float target = known && wanted ? HalfTan(static_cast<float>(wanted)) / HalfTan(normal) : 1;
  if (!known || view == View::kFixed || camera != g.camera || !(std::fabs(target - g.scale) > 1e-3f))
    g.scale = target;
  else if (dt > 0)
    g.scale += (target - g.scale) * (1 - std::exp(-kEase * dt));
  g.camera = camera;
  g.game = game;
  g.shown = g.scale == 1 ? game : 2 * std::atan(HalfTan(game) * g.scale) / kDegrees;
  return g.shown;
}

// The FOV a zoom starts from (0x10AC1512), as bits.
uint32_t t3r_camera_game_fov(uint32_t camera) {
  uint32_t v = R32(camera + kFov), shown;
  std::memcpy(&shown, &g.shown, 4);
  if (camera == g.camera && v == shown) std::memcpy(&v, &g.game, 4);
  return v;
}

// A scripted camera moves the view, and the tick leaves the FOV alone
// (0x10AC2D6D): it gets the game's.
void t3r_camera_scripted(uint32_t camera) {
  W32(camera + kFov, t3r_camera_game_fov(camera));
  g.camera = 0;
}

}  // extern "C"
