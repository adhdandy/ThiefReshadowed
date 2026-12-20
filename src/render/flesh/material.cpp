// The material's per-pass set-up (Material::SetupPass, 0x109569F0): shaders,
// blending, texture binding and the colour constants, as a native
// replacement over render:: (portable). See docs/RENDERER_MAP.md.
//
// The state cache's setters (already native, src/render/flesh/
// state_cache.cpp) and the material's texture binding are called back
// through the guest, in the original order, so their cache fields stay
// exactly as the original leaves them.

#include <cstdint>

#include "render/device.h"
#include "render/flesh/guest.h"
#include "runtime/recomp.h"

namespace {
using namespace t3r::flesh;
namespace r = t3r::render;

// D3DRS_*
enum : uint32_t {
  kZWriteEnable = 14,
  kAlphaTestEnable = 15,
  kSrcBlend = 19,
  kDestBlend = 20,
  kAlphaBlendEnable = 27,
  kStencilEnable = 52,
  kColorWriteEnable = 168,
};
// D3DBLEND_*
enum : uint32_t {
  kZero = 1, kOne = 2, kSrcAlpha = 5, kInvSrcAlpha = 6, kDestColor = 9,
};

// RenderState (the state cache) setters, __thiscall.
constexpr uint32_t kSetVertexShader = 0x109373D0u;
constexpr uint32_t kSetPixelShader = 0x10937400u;
constexpr uint32_t kSetPsConstant = 0x10937280u;        // (reg, const float4*)
constexpr uint32_t kSetPsConstantScalar = 0x10937310u;  // (reg, float)
constexpr uint32_t kSetTextureFactor = 0x10936B70u;     // (const float4*)
// Material::BindTextures(arg), __thiscall.
constexpr uint32_t kBindTextures = 0x109568F0u;

// Material fields.
namespace mat {
constexpr uint32_t kVertexShader = 0x1C;
constexpr uint32_t kPixelShader = 0x20;
constexpr uint32_t kPixelShaderBlend = 0x24;  // the alpha-tested variant
constexpr uint32_t kFlags = 0x30;             // also tested as non-zero
constexpr uint32_t kPassMask = 0x34;
constexpr uint32_t kConst1 = 0x3C, kConst2 = 0x40, kConst3 = 0x44;
constexpr uint32_t kAlphaTest = 0x4C;   // bool
constexpr uint32_t kTranslucent = 0x4E; // bool
constexpr uint32_t kColour = 0x70;      // float4
constexpr uint32_t kNoAlphaTest = 0x28C;  // bool
}  // namespace mat
constexpr uint32_t kFlagGlow = 0x20;  // additive-style blend, constant 5 set
// Engine options read by the opaque path's blend choice.
constexpr uint32_t kOptModulate2x = 0x10F2C8D5u;
constexpr uint32_t kOptNoModulate2x = 0x10F2C730u;

uint32_t Cache() { return R32(kRenderState); }
void CacheCall(Ctx* c, uint32_t fn, uint32_t a0) {
  c->ecx = Cache();
  Call(c, fn, a0);
}
void CacheCall(Ctx* c, uint32_t fn, uint32_t a0, uint32_t a1) { Method(c, Cache(), fn, a0, a1); }

// Passes a float4 to a cache setter through a guest stack temporary.
template <typename F>
void WithFloat4(Ctx* c, const float (&v)[4], F&& use) {
  c->esp -= 16u;
  const uint32_t at = c->esp;
  for (int i = 0; i < 4; ++i) WF32(at + 4u * i, v[i]);
  use(at);
  c->esp += 16u;
}

void Rs(uint32_t state, uint32_t value) { r::SetRenderState(state, value); }
}  // namespace

// 0x109569F0 bool Material::SetupPass(pass, a1, bindArg, a3, a4, tint):
// false when the material has no part in `pass` or lacks a shader.
// `tint` (or 0) points at an object whose float4 at +0x0C scales the
// material colour.
extern "C" void t3r_ovr_material_setup_pass(Ctx* c) {
  const uint32_t self = c->ecx, pass = Arg(c, 0), bindArg = Arg(c, 2), tint = Arg(c, 5);
  auto finish = [&](bool ok) {
    c->eax = (c->eax & 0xFFFFFF00u) | (ok ? 1u : 0u);
    Ret(c, 6);
  };
  if (!(R8(self + mat::kPassMask) & 4u)) return finish(false);
  Rs(kColorWriteEnable, pass == 1 ? 8u : 7u);
  if (!R32(self + mat::kVertexShader)) return finish(false);
  CacheCall(c, kSetVertexShader, R32(self + mat::kVertexShader));
  if (!R32(self + mat::kFlags)) return finish(false);

  uint32_t ps = R32(self + mat::kPixelShader);
  CacheCall(c, kSetPixelShader, ps);
  c->ecx = self;
  Call(c, kBindTextures, bindArg);
  Rs(kStencilEnable, 0);
  Rs(kZWriteEnable, 0);
  Rs(kAlphaBlendEnable, 1);

  auto alphaTested = [&](uint32_t src) {
    ps = R32(self + mat::kPixelShaderBlend);
    CacheCall(c, kSetPixelShader, ps);
    Rs(kAlphaTestEnable, 1);
    Rs(kSrcBlend, src);
    Rs(kDestBlend, kInvSrcAlpha);
  };
  if (R8(self + mat::kTranslucent)) {
    Rs(kZWriteEnable, 1);
    if (R8(self + mat::kAlphaTest)) {
      alphaTested(kOne);
    } else {
      Rs(kAlphaBlendEnable, 0);
      Rs(kSrcBlend, kOne);
      Rs(kDestBlend, kZero);
    }
  } else if (R8(self + mat::kFlags) & kFlagGlow) {
    Rs(kSrcBlend, kSrcAlpha);
    Rs(kDestBlend, 3u);  // SRCCOLOR
  } else if (R8(self + mat::kAlphaTest) && !R8(self + mat::kNoAlphaTest)) {
    alphaTested(kDestColor);
  } else {
    Rs(kSrcBlend, kDestColor);
    Rs(kDestBlend, R8(kOptModulate2x) && !R8(kOptNoModulate2x) ? 3u : kZero);
  }

  float colour[4];
  for (uint32_t i = 0; i < 4; ++i) {
    colour[i] = RF32(self + mat::kColour + 4u * i);
    if (tint) colour[i] = RF32(tint + 0x0Cu + 4u * i) * colour[i];
  }
  if (ps) {
    CacheCall(c, kSetPsConstantScalar, 1u, R32(self + mat::kConst1));
    CacheCall(c, kSetPsConstantScalar, 2u, R32(self + mat::kConst2));
    CacheCall(c, kSetPsConstantScalar, 3u, R32(self + mat::kConst3));
    if (R8(self + mat::kFlags) & kFlagGlow)
      CacheCall(c, kSetPsConstantScalar, 5u, tint ? R32(tint + 0x1Cu) : 0x3F800000u);
    WithFloat4(c, colour, [&](uint32_t at) { CacheCall(c, kSetPsConstant, 0u, at); });
  } else {
    WithFloat4(c, colour, [&](uint32_t at) { CacheCall(c, kSetTextureFactor, at); });
  }
  finish(true);
}

// The material's texture channels: nine RMatChannel objects of 0x38 bytes
// from +0x90, one per bit 0..8 of the flags at +0x30.
namespace {
constexpr uint32_t kChannels = 0x90, kChannelSize = 0x38;
constexpr uint32_t kChannelBind = 0x10955C80u;  // MatChannel::Bind(time, bool alpha)
constexpr uint32_t kResetStage = 0x10936BF0u;   // RenderState::ResetStage(stage)
constexpr uint32_t kResetStagesLodBias = 0x10937010u;

uint32_t Channel(uint32_t self, uint32_t i) { return self + kChannels + i * kChannelSize; }
void BindChannel(Ctx* c, uint32_t self, uint32_t i, uint32_t time, uint32_t alpha) {
  Method(c, Channel(self, i), kChannelBind, time, alpha);
}
void ResetStage(Ctx* c, uint32_t stage) {
  c->ecx = Cache();
  Call(c, kResetStage, stage);
}
}  // namespace

// 0x109568F0 Material::BindTextures(time): stages to defaults, the
// texture factor from the material's level (+0x3C), then its channels.
// One channel flag set: that channel alone. Otherwise channels 0, 3, 5, 6
// and 8, plus 1 and 7 when flag 0x40 is set and exactly two flags are
// (the original's 0x10952410 counts the flags; done here, it has no other
// effect).
extern "C" void t3r_ovr_material_bind_textures(Ctx* c) {
  const uint32_t self = c->ecx, time = Arg(c, 0);
  c->ecx = Cache();
  Call(c, kResetStagesLodBias);
  const uint32_t level =
      static_cast<uint32_t>(t3r_ftrunc64(static_cast<double>(RF32(self + mat::kConst1)) * 255.5));
  r::SetRenderState(60u, level * 0x01010101u);  // TEXTUREFACTOR

  const uint32_t flags = R32(self + mat::kFlags);
  uint32_t count = 0, last = 0;
  for (uint32_t i = 0; i < 9; ++i)
    if (flags & (1u << i)) ++count, last = i;
  const uint32_t alpha = R8(self + mat::kAlphaTest);
  if (count == 1) {
    BindChannel(c, self, last, time, alpha);
  } else {
    for (uint32_t i = 0; i < 9; ++i) {
      if (i == 2 || i == 4) continue;
      if ((i == 1 || i == 7) && !((flags & 0x40u) && count == 2)) continue;
      BindChannel(c, self, i, time, alpha);
    }
  }
  Ret(c, 1);
}

// 0x10956850 Material::BindGlowTexture(): channel 4 on its own stage when
// flags 0x04 and 0x10 are both set, else stage 0 to defaults.
extern "C" void t3r_ovr_material_bind_glow(Ctx* c) {
  const uint32_t self = c->ecx, flags = R32(self + mat::kFlags);
  if ((flags & 0x04u) && (flags & 0x10u))
    BindChannel(c, self, 4, 0, 1);
  else
    ResetStage(c, 0);
  Ret(c, 0);
}

// 0x10956880 Material::BindDetailTextures(bool withChannel2): channel 1
// (flag 0x02), else channel 7 (flag 0x80), else stage 0 to defaults; then,
// when asked, channel 2 (flag 0x04) or stage 2 to defaults.
extern "C" void t3r_ovr_material_bind_detail(Ctx* c) {
  const uint32_t self = c->ecx;
  const bool withChannel2 = R8(c->esp + 4u) != 0;
  const uint32_t flags = R32(self + mat::kFlags);
  if (flags & 0x02u)
    BindChannel(c, self, 1, 0, 0);
  else if (flags & 0x80u)
    BindChannel(c, self, 7, 0, 0);
  else
    ResetStage(c, 0);
  if (withChannel2) {
    if (R8(self + mat::kFlags) & 0x04u)
      BindChannel(c, self, 2, 0, 1);
    else
      ResetStage(c, 2);
  }
  Ret(c, 1);
}
