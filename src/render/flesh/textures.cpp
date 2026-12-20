// Texture stages: the RenderState helpers that reset stages to defaults and
// set their sampling, and the material channel's binding of its texture
// and combiner to a stage, as native replacements over render:: (portable).
// See docs/RENDERER_MAP.md, "State cache object".
//
// Stage states use Direct3D 8's numbering. The state cache's per-stage
// texture (RenderState +0x1C, 8 stages) is kept exactly as the original
// keeps it, since recompiled code reads it too.

#include <cstdint>

#include "render/device.h"
#include "render/flesh/guest.h"

namespace {
using namespace t3r::flesh;
namespace r = t3r::render;

// D3DTSS_*
enum : uint32_t {
  kColorOp = 1,
  kColorArg1 = 2,
  kColorArg2 = 3,
  kAlphaOp = 4,
  kAlphaArg1 = 5,
  kAlphaArg2 = 6,
  kTexCoordIndex = 11,
  kAddressU = 13,
  kAddressV = 14,
  kBorderColor = 15,
  kMagFilter = 16,
  kMinFilter = 17,
  kMipFilter = 18,
  kMipMapLodBias = 19,
  kTextureTransformFlags = 24,
};
// The filter the engine uses for magnification and minification (the
// [Flesh] settings), a global.
constexpr uint32_t kFilterSetting = 0x10EFEFB8u;
// The texture bound to stage 0 when a material channel leaves it empty.
constexpr uint32_t kDefaultTexture = 0x10F34478u;
constexpr uint32_t kNoStage = 0xFFFFFFFFu;

uint32_t StageTextureSlot(uint32_t stage) { return R32(kRenderState) + 0x1Cu + stage * 4u; }

void Tss(uint32_t stage, uint32_t type, uint32_t value) { r::SetTextureStageState(stage, type, value); }
void Wrap(uint32_t stage, uint32_t value) { r::SetRenderState(r::kRsWrap0 + stage, value); }

// Stage `stage` back to its defaults (texture none, coordinates `stage`,
// combiner off, linear filtering, wrap addressing). `lodBias`: the variant
// that also sets the LOD bias to -1 and mip filter linear.
void ResetStage(uint32_t self, uint32_t stage, bool lodBias) {
  W32(self + 0x1Cu + stage * 4u, 0u);
  r::SetTexture(stage, 0u);
  Tss(stage, kTexCoordIndex, stage);
  Tss(stage, kTextureTransformFlags, 0u);
  if (lodBias) Tss(stage, kBorderColor, 0u);
  Tss(stage, kColorOp, 1u);
  Tss(stage, kAlphaOp, 1u);
  if (lodBias) {
    Tss(stage, kMipMapLodBias, 0xBF800000u);  // -1.0f
    Tss(stage, kMipFilter, 2u);
  } else {
    Tss(stage, kMipFilter, 0u);
  }
  Tss(stage, kMinFilter, R32(kFilterSetting));
  Tss(stage, kMagFilter, R32(kFilterSetting));
  Tss(stage, kAddressU, 1u);
  Tss(stage, kAddressV, 1u);
  Wrap(stage, 8u);
}

// The material channel object (RMatChannel).
namespace ch {
constexpr uint32_t kStage = 0x04;
constexpr uint32_t kEnabled = 0x0C;   // bool
constexpr uint32_t kMipFilter = 0x10;  // 0 = none (then point min filter)
constexpr uint32_t kAddress = 0x14;   // 1 clamp, 2 mirror, 3 border, else wrap
constexpr uint32_t kTexture = 0x18;   // texture-library entry, +0x30 the device texture
constexpr uint32_t kSource = 0x1C;    // animated source, or 0
constexpr uint32_t kColorArg1 = 0x20, kColorArg2 = 0x24, kColorOp = 0x28;
constexpr uint32_t kAlphaArg1 = 0x2C, kAlphaArg2 = 0x30, kAlphaOp = 0x34;
}  // namespace ch

// The channel's texture follows its source (0x1095B040 update(time),
// 0x1095B070 current entry), when it has one.
void UpdateSource(Ctx* c, uint32_t self, uint32_t arg) {
  if (!R32(self + ch::kSource)) return;
  c->ecx = R32(self + ch::kSource);
  Call(c, 0x1095B040u, arg);
  c->ecx = R32(self + ch::kSource);
  W32(self + ch::kTexture, Call(c, 0x1095B070u));
}

// The channel's texture on `stage` (through the state cache's copy), its
// sampling (0x10955B20, guest call: replaced too), and its combiner.
// `stageField`: re-read the stage from the channel for each state, as
// 0x10955C80 does.
void BindChannel(Ctx* c, uint32_t self, uint32_t stage, bool alpha, bool stageField) {
  const uint32_t tex = R32(R32(self + ch::kTexture) + 0x30u);
  const uint32_t slot = StageTextureSlot(stage);
  if (R32(slot) != tex) {
    r::SetTexture(stage, tex);
    W32(slot, tex);
  }
  c->ecx = self;
  Call(c, 0x10955B20u, stage);
  auto st = [&] { return stageField ? R32(self + ch::kStage) : stage; };
  Tss(st(), kTextureTransformFlags, 0u);
  Tss(st(), kColorArg1, R32(self + ch::kColorArg1));
  Tss(st(), kColorArg2, R32(self + ch::kColorArg2));
  Tss(st(), kColorOp, R32(self + ch::kColorOp));
  if (alpha) {
    Tss(st(), kAlphaArg1, R32(self + ch::kAlphaArg1));
    Tss(st(), kAlphaArg2, R32(self + ch::kAlphaArg2));
    Tss(st(), kAlphaOp, R32(self + ch::kAlphaOp));
  }
}
}  // namespace

// 0x10936BF0 RenderState::ResetStage(stage); -1 does nothing.
extern "C" void t3r_ovr_rs_reset_stage(Ctx* c) {
  const uint32_t stage = Arg(c, 0);
  if (stage != kNoStage) ResetStage(c->ecx, stage, false);
  Ret(c, 1);
}

// 0x10936CF0 RenderState::ResetStages(): stages 0..3.
extern "C" void t3r_ovr_rs_reset_stages(Ctx* c) {
  for (uint32_t stage = 0; stage < 4; ++stage) ResetStage(c->ecx, stage, false);
  Ret(c, 0);
}

// 0x10937010 RenderState::ResetStagesLodBias(): stages 0..3, with LOD bias
// -1 and linear mip filtering.
extern "C" void t3r_ovr_rs_reset_stages_lod_bias(Ctx* c) {
  for (uint32_t stage = 0; stage < 4; ++stage) ResetStage(c->ecx, stage, true);
  Ret(c, 0);
}

// 0x10936EB0 RenderState::SetStageFilter(stage, bool mipmapped): clamp
// addressing, no wrap; -1 does nothing.
extern "C" void t3r_ovr_rs_set_stage_filter(Ctx* c) {
  const uint32_t stage = Arg(c, 0);
  if (stage != kNoStage) {
    if (R8(c->esp + 8u)) {
      Tss(stage, kMipFilter, 2u);
      Tss(stage, kMagFilter, R32(kFilterSetting));
    } else {
      Tss(stage, kMipFilter, 0u);
      Tss(stage, kMagFilter, 2u);
    }
    Tss(stage, kAddressU, 3u);
    Tss(stage, kAddressV, 3u);
    Wrap(stage, 0u);
  }
  Ret(c, 2);
}

// 0x10955B20 MatChannel::SetSampling(stage): addressing and filtering from
// the channel; -1 does nothing.
extern "C" void t3r_ovr_channel_set_sampling(Ctx* c) {
  const uint32_t self = c->ecx, stage = Arg(c, 0);
  if (stage != kNoStage) {
    uint32_t address, wrap = 0u;
    switch (R32(self + ch::kAddress)) {
      case 1: address = 3u; break;
      case 2: address = 2u; break;
      case 3: address = 4u; break;
      default: address = 1u; wrap = 8u; break;
    }
    Tss(stage, kAddressU, address);
    Tss(stage, kAddressV, address);
    Wrap(stage, wrap);
    if (const uint32_t mip = R32(self + ch::kMipFilter)) {
      Tss(stage, kMipFilter, mip);
      Tss(stage, kMagFilter, R32(kFilterSetting));
    } else {
      Tss(stage, kMipFilter, 0u);
      Tss(stage, kMagFilter, 2u);
    }
  }
  Ret(c, 1);
}

// 0x10955C80 MatChannel::Bind(time, bool alpha): on the channel's own stage.
extern "C" void t3r_ovr_channel_bind(Ctx* c) {
  const uint32_t self = c->ecx, time = Arg(c, 0);
  const bool alpha = R8(c->esp + 8u) != 0;
  UpdateSource(c, self, time);
  if (R8(self + ch::kEnabled) && R32(self + ch::kStage) != kNoStage)
    BindChannel(c, self, R32(self + ch::kStage), alpha, true);
  Ret(c, 2);
}

// 0x10955DB0 MatChannel::BindTo(stage, time, bool alpha). A disabled
// channel (or stage -1) leaves the stage empty, or on stage 0 the default
// texture, with the combiner off.
extern "C" void t3r_ovr_channel_bind_to(Ctx* c) {
  const uint32_t self = c->ecx, stage = Arg(c, 0), time = Arg(c, 1);
  const bool alpha = R8(c->esp + 12u) != 0;
  UpdateSource(c, self, time);
  if (R8(self + ch::kEnabled) && stage != kNoStage) {
    BindChannel(c, self, stage, alpha, false);
  } else {
    const uint32_t tex = stage == 0u ? R32(kDefaultTexture) : 0u;
    const uint32_t slot = StageTextureSlot(stage);
    if (R32(slot) != tex) {
      r::SetTexture(stage, tex);
      W32(slot, tex);
    }
    Tss(stage, kColorOp, 1u);
    Tss(stage, kAlphaOp, 1u);
    Tss(stage, kMipFilter, 0u);
    Tss(stage, kAddressU, 1u);
    Tss(stage, kAddressV, 1u);
    Wrap(stage, 8u);
  }
  Ret(c, 3);
}
