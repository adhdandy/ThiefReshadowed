// The characters' shadow mesh, built on the processor every frame: a native
// replacement (portable). See docs/RENDERER_MAP.md, "Shadow volumes".
#include <cmath>
#include <cstdint>

#include "render/flesh/guest.h"

namespace {
using namespace t3r::flesh;

// The skinned positions (three floats each), and the BlendMesh's methods.
constexpr uint32_t kSkinnedPositions = 0x10F354CCu;
constexpr uint32_t kLockShadowVertices = 0x1094E7A0u;    // __thiscall (0) -> the vertices, or 0
constexpr uint32_t kUnlockShadowVertices = 0x1094DFD0u;  // __thiscall ()

struct Vertex {  // of the shadow vertex buffer
  float position[3];
  uint32_t normal;  // 0x00XXYYZZ, 0..255 for -1..1
};
}  // namespace

// 0x109B2D80 (the character in eax): each triangle of the current LOD gets
// its own three vertices, with the triangle's normal. The vertex shader
// moves those that face away from the light.
extern "C" void t3r_ovr_character_shadow_mesh(Ctx* c) {
  const uint32_t mesh = c->eax + 0x1BCu;
  c->ecx = mesh;
  const uint32_t locked = Call(c, kLockShadowVertices, 0u);
  if (locked) {
    const uint32_t lod = R32(mesh + 0x108u) + R32(mesh + 0x110u) * 40u;
    const auto vertices = static_cast<int32_t>(R32(lod + 0x20u));
    const auto* index = static_cast<const uint16_t*>(static_cast<const void*>(T3R_PTR(R32(lod + 0x1Cu))));
    const auto* positions = static_cast<const float*>(static_cast<const void*>(T3R_PTR(R32(kSkinnedPositions))));
    auto* out = static_cast<Vertex*>(static_cast<void*>(T3R_PTR(locked)));
    for (int32_t i = 0; i < vertices; i += 3, index += 3, out += 3) {
      const float* a = positions + index[0] * 3u;
      const float* b = positions + index[1] * 3u;
      const float* d = positions + index[2] * 3u;
      const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
      const float vx = d[0] - a[0], vy = d[1] - a[1], vz = d[2] - a[2];
      const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
      const float length2 = nx * nx + ny * ny + nz * nz;
      // A triangle without area has no normal (the original divides by 0).
      const float scale = length2 > 0 ? 127.5f / std::sqrt(length2) : 0.0f;
      const auto byte = [&](float n) { return static_cast<uint32_t>(static_cast<int32_t>(n * scale + 127.5f)) & 0xFFu; };
      const uint32_t normal = byte(nx) << 16 | byte(ny) << 8 | byte(nz);
      // In order and whole: the buffer may be write-combined memory.
      out[0] = {{a[0], a[1], a[2]}, normal};
      out[1] = {{b[0], b[1], b[2]}, normal};
      out[2] = {{d[0], d[1], d[2]}, normal};
    }
    c->ecx = mesh;
    Call(c, kUnlockShadowVertices);
  }
  Ret(c, 0);
}
