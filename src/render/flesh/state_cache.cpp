// The renderer's state cache object (RenderState, the global at 0x10F31BE0)
// and the per-object transform upload: native replacements that go through
// render:: instead of calling the Direct3D device (portable).
//
// Each function keeps the guest object's cache fields exactly as the
// original does, since recompiled code that is not replaced yet reads and
// resets them too. See docs/RENDERER_MAP.md, "State cache object".

#include <cstdint>
#include <cstring>

#include "render/device.h"
#include "runtime/recomp.h"

namespace {
namespace rs {  // RenderState fields
constexpr uint32_t kStream = 0x0C;       // vertex buffer, stride (+0x10)
constexpr uint32_t kIndices = 0x14;      // index buffer, base vertex (+0x18)
constexpr uint32_t kVsConsts = 0x2C;     // 96 float4 registers
constexpr uint32_t kPsConsts = 0x62C;    // 8 float4 registers
constexpr uint32_t kPixelShader = 0x6AC;
constexpr uint32_t kVertexShader = 0x6B0;
constexpr uint32_t kPendingClear = 0x6B4;  // D3DCLEAR_* bits still to clear
}  // namespace rs

// Returns from a __stdcall / __thiscall function with `args` dword arguments.
void Ret(Ctx* c, uint32_t args) { c->esp += 4u + 4u * args; }
uint32_t Arg(Ctx* c, uint32_t i) { return R32(c->esp + 4u + 4u * i); }

// MSVC's _ftol2 of a float scaled by 255 (the x87 product of two floats is
// exact in a double), low 32 bits.
uint32_t Byte255(float v) { return static_cast<uint32_t>(t3r_ftrunc64(static_cast<double>(v) * 255.0)); }

// The float4 cache entry at `cache` against `v` (fucompp: NaN differs,
// +0 == -0).
bool SameFloat4(uint32_t cache, const float* v) {
  for (int i = 0; i < 4; ++i)
    if (!(RF32(cache + 4u * i) == v[i])) return false;
  return true;
}
}  // namespace

// 0x109373D0 RenderState::SetVertexShader(handle). 0 leaves the shader set.
extern "C" void t3r_ovr_rs_set_vertex_shader(Ctx* c) {
  const uint32_t self = c->ecx, h = Arg(c, 0);
  if (h && R32(self + rs::kVertexShader) != h) {
    t3r::render::SetVertexShader(h);
    W32(self + rs::kVertexShader, h);
  }
  Ret(c, 1);
}

// 0x10937400 RenderState::SetPixelShader(handle), 0 included.
extern "C" void t3r_ovr_rs_set_pixel_shader(Ctx* c) {
  const uint32_t self = c->ecx, h = Arg(c, 0);
  if (R32(self + rs::kPixelShader) != h) {
    t3r::render::SetPixelShader(h);
    W32(self + rs::kPixelShader, h);
  }
  Ret(c, 1);
}

// 0x10936B20 RenderState::SetIndices(ib, baseVertex). A null buffer only
// forgets the cached one.
extern "C" void t3r_ovr_rs_set_indices(Ctx* c) {
  const uint32_t self = c->ecx, ib = Arg(c, 0), base = Arg(c, 1);
  if (!ib) {
    W32(self + rs::kIndices, 0u);
  } else if (ib != R32(self + rs::kIndices) || base != R32(self + rs::kIndices + 4u)) {
    t3r::render::SetIndices(ib, base);
    W32(self + rs::kIndices, ib);
    W32(self + rs::kIndices + 4u, base);
  }
  Ret(c, 2);
}

// 0x10936AC0 RenderState::SetStream(vb, stride), stream 0. A null buffer or
// stride only forgets the cached one.
extern "C" void t3r_ovr_rs_set_stream(Ctx* c) {
  const uint32_t self = c->ecx, vb = Arg(c, 0), stride = Arg(c, 1);
  if (!vb || !stride) {
    W32(self + rs::kStream, 0u);
    W32(self + rs::kStream + 4u, 0u);
  } else if (vb != R32(self + rs::kStream) || stride != R32(self + rs::kStream + 4u)) {
    t3r::render::SetStreamSource(0u, vb, stride);
    W32(self + rs::kStream, vb);
    W32(self + rs::kStream + 4u, stride);
  }
  Ret(c, 2);
}

// 0x10937140 RenderState::SetVSConstant(reg, const float4*): one register,
// only while a vertex shader is set.
extern "C" void t3r_ovr_rs_set_vs_constant(Ctx* c) {
  const uint32_t self = c->ecx, reg = Arg(c, 0), src = Arg(c, 1);
  if (R32(self + rs::kVertexShader)) {
    const uint32_t cache = self + rs::kVsConsts + reg * 16u;
    float v[4];
    std::memcpy(v, T3R_PTR(src), sizeof v);
    if (!SameFloat4(cache, v)) {
      t3r::render::SetVertexShaderConstants(reg, v, 1u);
      std::memcpy(T3R_PTR(cache), v, sizeof v);
    }
  }
  Ret(c, 2);
}

// 0x10937280 RenderState::SetPSConstant(reg, const float4*): one register,
// only while a pixel shader is set.
extern "C" void t3r_ovr_rs_set_ps_constant(Ctx* c) {
  const uint32_t self = c->ecx, reg = Arg(c, 0), src = Arg(c, 1);
  if (R32(self + rs::kPixelShader)) {
    const uint32_t cache = self + rs::kPsConsts + reg * 16u;
    float v[4];
    std::memcpy(v, T3R_PTR(src), sizeof v);
    if (!SameFloat4(cache, v)) {
      t3r::render::SetPixelShaderConstants(reg, v, 1u);
      std::memcpy(T3R_PTR(cache), v, sizeof v);
    }
  }
  Ret(c, 2);
}

// 0x10937310 RenderState::SetPSConstant(reg, float): the value in all four
// components.
extern "C" void t3r_ovr_rs_set_ps_constant_scalar(Ctx* c) {
  const uint32_t self = c->ecx, reg = Arg(c, 0);
  if (R32(self + rs::kPixelShader)) {
    const uint32_t cache = self + rs::kPsConsts + reg * 16u;
    const float f = RF32(c->esp + 8u);
    const float v[4] = {f, f, f, f};
    if (!SameFloat4(cache, v)) {
      t3r::render::SetPixelShaderConstants(reg, v, 1u);
      std::memcpy(T3R_PTR(cache), v, sizeof v);
    }
  }
  Ret(c, 2);
}

// 0x10936B70 RenderState::SetTextureFactor(const float4* rgba), not cached.
// The alpha byte is not masked, as in the original.
extern "C" void t3r_ovr_rs_set_texture_factor(Ctx* c) {
  const uint32_t v = Arg(c, 0);
  uint32_t color = Byte255(RF32(v + 12u));
  color = color << 8 | (Byte255(RF32(v)) & 0xFFu);
  color = color << 8 | (Byte255(RF32(v + 4u)) & 0xFFu);
  color = color << 8 | (Byte255(RF32(v + 8u)) & 0xFFu);
  t3r::render::SetRenderState(t3r::render::kRsTextureFactor, color);
  Ret(c, 1);
}

// 0x10936890 RenderState::Clear(r, g, b, a): carries out the clear that
// BeginView left pending (+0x6B4). Only the combinations the game uses do
// anything; z is cleared to 1 and stencil to 0.
extern "C" void t3r_ovr_rs_clear(Ctx* c) {
  using namespace t3r::render;
  const uint32_t self = c->ecx;
  const uint32_t pending = R32(self + rs::kPendingClear);
  // The colour byte order of the original: a1 low byte, then a4 unmasked
  // above it, then a2 and a3.
  auto color = [&] {
    uint32_t v = Byte255(RF32(c->esp + 4u)) & 0xFFu;
    v |= Byte255(RF32(c->esp + 16u)) << 8;
    v = v << 8 | (Byte255(RF32(c->esp + 8u)) & 0xFFu);
    return v << 8 | (Byte255(RF32(c->esp + 12u)) & 0xFFu);
  };
  switch (pending) {
    case 0u:
      break;
    case 7u:
      Clear(kClearTarget | kClearZBuffer | kClearStencil, color(), 1.0f, 0u);
      W32(self + rs::kPendingClear, 0u);
      break;
    case 1u:
      Clear(kClearTarget, color(), 1.0f, 0u);
      W32(self + rs::kPendingClear, pending & ~1u);
      break;
    case 6u:
      Clear(kClearZBuffer | kClearStencil, 0u, 1.0f, 0u);
      W32(self + rs::kPendingClear, pending & ~6u);
      break;
    case 4u:
      Clear(kClearStencil, 0u, 1.0f, 0u);
      W32(self + rs::kPendingClear, pending & ~4u);
      break;
    default:
      break;
  }
  Ret(c, 4);
}

// 0x10919190 (cdecl, one argument): an object's world matrix. Sets the
// WORLD transform, and the vertex shader constants the 1.1 shaders read:
// c1..c4 = transpose(world * viewProjection) and c12..c15 = transpose(world).
// The camera's view-projection matrix is at +0x124 of the camera
// [0x10F2C8C0]; nothing happens without a camera. The matrix products are
// the game's own D3DX functions (guest code), for identical results.
extern "C" void t3r_ovr_set_object_transform(Ctx* c) {
  constexpr uint32_t kCamera = 0x10F2C8C0u;
  constexpr uint32_t kD3DXMatrixMultiply = 0x10D67F9Au;  // __stdcall (out, a, b)
  constexpr uint32_t kD3DXMatrixTranspose = 0x10D681E3u;  // __stdcall (out, m)
  const uint32_t camera = R32(kCamera);
  if (camera) {
    const uint32_t src = Arg(c, 0);
    c->esp -= 0x80u;  // two matrices, as the original's frame
    const uint32_t world = c->esp, wvp = c->esp + 0x40u;
    std::memcpy(T3R_PTR(world), T3R_PTR(src), 0x40u);
    t3r::render::SetTransform(t3r::render::kTransformWorld, T3R_PTR(world));
    PUSH32(camera + 0x124u);
    PUSH32(world);
    PUSH32(wvp);
    PUSH32(0u);  // return address (unused)
    t3r_call(c, kD3DXMatrixMultiply);
    PUSH32(wvp);
    PUSH32(wvp);
    PUSH32(0u);
    t3r_call(c, kD3DXMatrixTranspose);
    t3r::render::SetVertexShaderConstants(1u, T3R_PTR(wvp), 4u);
    PUSH32(world);
    PUSH32(world);
    PUSH32(0u);
    t3r_call(c, kD3DXMatrixTranspose);
    t3r::render::SetVertexShaderConstants(12u, T3R_PTR(world), 4u);
    c->esp += 0x80u;
  }
  Ret(c, 0);
}
