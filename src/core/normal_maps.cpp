// Native normal-map rebuild (portable): see the comment below.

#include <cstdint>
#include <cstring>
#include <mutex>

#include "runtime/recomp.h"

// The normal-map rebuild after a level's textures load (0x10929030): every
// texel of every mip of the decoded (A8R8G8B8) normal map is unpacked to a
// vector, (c / 255 - 0.5) * 2 per channel, and packed again by 0x10928AA0,
// (v + 1) * 127.5 through _ftol2, with alpha 0xFF. Recompiled, that was a
// quarter of a level load, walked column by column. Each channel depends on
// its own 8 bits only, so the same arithmetic (as the recompiled x87 does it:
// doubles, rounded to float where the original stores a float) is done
// for the 256 values once, and the texels are mapped through those tables.
namespace {
uint8_t g_normalLut[3][256];  // R, G, B

float GuestFloat(uint32_t va) {
  float f;
  std::memcpy(&f, T3R_PTR(va), 4);
  return f;
}

uint8_t Ftol(double v) {  // _ftol2, low byte (the caller keeps al)
  return static_cast<uint8_t>(
      (v >= -9223372036854775808.0 && v < 9223372036854775808.0) ? static_cast<int64_t>(v) : INT64_MIN);
}

void BuildNormalLut() {
  const double k1 = GuestFloat(0x10E49AC8u);  // 1/255
  const double k2 = GuestFloat(0x10E499A0u);  // 0.5
  const double k3 = GuestFloat(0x10E49684u);  // 1.0
  const double k4 = GuestFloat(0x10E49928u);  // 127.5
  for (int c = 0; c < 256; ++c) {
    // Unpack (0x10929162..0x109291E3): R and G stay on the x87 stack until
    // stored as the vector's x and y; B is stored as a float first.
    double t = c * k1 - k2;
    const float x = static_cast<float>(t + t), y = x;
    const double tb = static_cast<double>(static_cast<float>(c * k1)) - k2;
    const float z = static_cast<float>(tb + tb);
    // Pack (0x10928AA0): x' scaled and stored, y' scaled on the stack, z'
    // stored, then scaled and stored.
    const float xs = static_cast<float>((static_cast<double>(x) + k3) * k4);
    const double ys = (static_cast<double>(y) + k3) * k4;
    const float zz = static_cast<float>(static_cast<double>(z) + k3);
    const float zs = static_cast<float>(static_cast<double>(zz) * k4);
    g_normalLut[0][c] = Ftol(xs);
    g_normalLut[1][c] = Ftol(ys);
    g_normalLut[2][c] = Ftol(zs);
  }
}
}  // namespace

extern "C" void t3r_rebuild_normals(uint32_t srcBits, int32_t srcPitch, uint32_t dstBits,
                                    int32_t dstPitch, uint32_t w, uint32_t h) {
  static std::once_flag once;
  std::call_once(once, BuildNormalLut);
  for (uint32_t y = 0; y < h; ++y) {
    const auto* s = reinterpret_cast<const uint32_t*>(T3R_PTR(srcBits + y * srcPitch));
    auto* d = reinterpret_cast<uint32_t*>(T3R_PTR(dstBits + y * dstPitch));
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t p = s[x];
      d[x] = 0xFF000000u | static_cast<uint32_t>(g_normalLut[0][(p >> 16) & 255]) << 16 |
             static_cast<uint32_t>(g_normalLut[1][(p >> 8) & 255]) << 8 | g_normalLut[2][p & 255];
    }
  }
}
