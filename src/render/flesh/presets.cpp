// Pass presets: the fixed render-state sets a pass starts from, chosen by
// the dispatchers 0x10938F10 and 0x10938FE0, and the 2D preset. Native
// replacements over render:: (portable). See docs/RENDERER_MAP.md, "Pass
// presets".
//
// Each preset first resets the texture stages (RenderState 0x10936CF0, or
// 0x10937010 with LOD bias), on the RenderState in ecx as its caller left
// it, then sets its states in the original order. The states go straight
// to the device, not through the state cache, as in the original.

#include <cstdint>

#include "render/device.h"
#include "render/flesh/guest.h"
#include "runtime/recomp.h"

namespace {
using namespace t3r::flesh;
namespace r = t3r::render;

// D3DRS_*
enum : uint32_t {
  kZEnable = 7,
  kShadeMode = 9,
  kZWriteEnable = 14,
  kAlphaTestEnable = 15,
  kSrcBlend = 19,
  kDestBlend = 20,
  kCullMode = 22,
  kZFunc = 23,
  kAlphaRef = 24,
  kAlphaFunc = 25,
  kDitherEnable = 26,
  kAlphaBlendEnable = 27,
  kFogEnable = 28,
  kSpecularEnable = 29,
  kZBias = 47,
  kStencilEnable = 52,
  kStencilFail = 53,
  kStencilZFail = 54,
  kStencilPass = 55,
  kStencilRef = 57,
  kStencilMask = 58,
  kStencilWriteMask = 59,
  kTextureFactor = 60,
  kLighting = 137,
  kColorVertex = 141,
  kNormalizeNormals = 143,
  kColorWriteEnable = 168,
};
// D3DTSS_*
enum : uint32_t {
  kColorOp = 1, kColorArg1 = 2, kColorArg2 = 3, kAlphaOp = 4, kAlphaArg1 = 5, kAlphaArg2 = 6,
  kTexCoordIndex = 11, kAddressU = 13, kAddressV = 14, kMagFilter = 16, kMinFilter = 17,
  kMipFilter = 18, kTextureTransformFlags = 24,
};

constexpr uint32_t kResetStages = 0x10936CF0u;
constexpr uint32_t kResetStagesLodBias = 0x10937010u;

struct State {
  uint32_t state, value;
};

template <size_t N>
void Apply(Ctx* c, uint32_t reset, const State (&states)[N]) {
  Call(c, reset);
  for (const State& s : states) r::SetRenderState(s.state, s.value);
}
template <size_t N>
void Preset(Ctx* c, uint32_t reset, const State (&states)[N]) {
  Apply(c, reset, states);
  Ret(c, 0);
}

constexpr State kOpaque[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 0}, {kAlphaTestEnable, 0}, {kAlphaRef, 4},
    {kSrcBlend, 2},      {kDestBlend, 1},        {kCullMode, 3},        {kShadeMode, 1},
    {kDitherEnable, 0},  {kLighting, 0},         {kColorVertex, 0},     {kSpecularEnable, 0},
    {kColorWriteEnable, 0xF},
};
constexpr State kAdditive[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 1}, {kSrcBlend, 2},     {kDestBlend, 2},
    {kAlphaTestEnable, 1}, {kAlphaRef, 4},       {kCullMode, 3},     {kShadeMode, 2},
    {kDitherEnable, 1},  {kColorWriteEnable, 7}, {kLighting, 0},     {kColorVertex, 0},
    {kSpecularEnable, 0},
};
constexpr State kZEqualNoWrite[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 0}, {kAlphaTestEnable, 0}, {kAlphaRef, 4},
    {kZEnable, 1},       {kZWriteEnable, 0},     {kZFunc, 4},           {kShadeMode, 2},
    {kLighting, 0},      {kColorVertex, 0},      {kSpecularEnable, 0},  {kColorWriteEnable, 7},
};
constexpr State kDefaults[] = {
    {kTextureFactor, 0},    {kStencilEnable, 0},  {kStencilRef, 0},     {kStencilMask, 0xFFFFFFFFu},
    {kStencilWriteMask, 0xFFFFFFFFu}, {kStencilZFail, 1}, {kStencilFail, 1}, {kStencilPass, 1},
    {kAlphaTestEnable, 0},  {kAlphaBlendEnable, 0}, {kAlphaRef, 4},     {kZBias, 0},
    {kCullMode, 3},         {kNormalizeNormals, 0}, {kShadeMode, 2},    {kDitherEnable, 1},
    {kLighting, 0},         {kColorVertex, 1},    {kSpecularEnable, 0},
};
constexpr State kZEqualSpecular[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 0}, {kAlphaTestEnable, 0}, {kAlphaRef, 4},
    {kAlphaFunc, 5},     {kZEnable, 1},          {kZWriteEnable, 0},    {kZFunc, 4},
    {kZBias, 0},         {kCullMode, 3},         {kShadeMode, 2},       {kLighting, 0},
    {kDitherEnable, 1},  {kSpecularEnable, 1},   {kFogEnable, 0},       {kColorWriteEnable, 7},
};
constexpr State kOpaqueVertexColour[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 0}, {kAlphaTestEnable, 0}, {kAlphaRef, 4},
    {kZBias, 0},         {kCullMode, 3},         {kLighting, 0},        {kColorVertex, 1},
    {kSpecularEnable, 0}, {kColorWriteEnable, 0xF}, {kShadeMode, 2},    {kDitherEnable, 1},
    {kFogEnable, 0},
};
constexpr State kDestAlphaBlend[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 1}, {kSrcBlend, 7},     {kDestBlend, 2},
    {kAlphaTestEnable, 0}, {kAlphaRef, 4},       {kAlphaFunc, 5},    {kCullMode, 3},
    {kLighting, 0},      {kColorVertex, 1},      {kSpecularEnable, 0}, {kColorWriteEnable, 7},
};
constexpr State kNoZWrite[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 0}, {kAlphaTestEnable, 0}, {kAlphaRef, 4},
    {kZWriteEnable, 0},  {kCullMode, 3},         {kLighting, 0},        {kColorWriteEnable, 7},
};
constexpr State kAlphaBlend[] = {
    {kStencilEnable, 0}, {kAlphaBlendEnable, 1}, {kSrcBlend, 5},     {kDestBlend, 6},
    {kAlphaTestEnable, 0}, {kAlphaRef, 4},       {kCullMode, 3},     {kLighting, 0},
    {kColorVertex, 1},   {kSpecularEnable, 0},   {kColorWriteEnable, 7},
};
}  // namespace

// 0x10938230 opaque, no blend.
extern "C" void t3r_ovr_preset_opaque(Ctx* c) { Preset(c, kResetStages, kOpaque); }
// 0x10938330 additive, alpha test.
extern "C" void t3r_ovr_preset_additive(Ctx* c) { Preset(c, kResetStages, kAdditive); }
// 0x10938430 z-equal, no z write (ambient after the z pass).
extern "C" void t3r_ovr_preset_zequal(Ctx* c) { Preset(c, kResetStages, kZEqualNoWrite); }
// 0x10938520 stencil and general defaults.
extern "C" void t3r_ovr_preset_defaults(Ctx* c) { Preset(c, kResetStagesLodBias, kDefaults); }
// 0x10938690 z-equal, specular.
extern "C" void t3r_ovr_preset_zequal_specular(Ctx* c) { Preset(c, kResetStagesLodBias, kZEqualSpecular); }
// 0x109387C0 opaque, vertex colour.
extern "C" void t3r_ovr_preset_vertex_colour(Ctx* c) { Preset(c, kResetStages, kOpaqueVertexColour); }
// 0x109388C0 dest-alpha blend.
extern "C" void t3r_ovr_preset_dest_alpha(Ctx* c) { Preset(c, kResetStages, kDestAlphaBlend); }
// 0x109389B0 no z write.
extern "C" void t3r_ovr_preset_no_zwrite(Ctx* c) { Preset(c, kResetStages, kNoZWrite); }
// 0x10938A50 alpha blend.
extern "C" void t3r_ovr_preset_alpha_blend(Ctx* c) { Preset(c, kResetStages, kAlphaBlend); }

// The pass a preset dispatcher starts: clears the lighting manager's
// per-pass field (+0x2FC of the object at 0x10F2C8E4), when there is one.
static void ClearPassField() {
  if (const uint32_t lights = R32(0x10F2C8E4u)) W32(lights + 0x2FCu, 0u);
}

// 0x10938F10 SetPassPreset(pass): 1 opaque, 2 additive, 3 defaults,
// 4 vertex colour, 5 dest-alpha, 6 alpha blend; anything else none.
extern "C" void t3r_ovr_preset_select(Ctx* c) {
  ClearPassField();
  switch (Arg(c, 0)) {
    case 1: Apply(c, kResetStages, kOpaque); break;
    case 2: Apply(c, kResetStages, kAdditive); break;
    case 3: Apply(c, kResetStagesLodBias, kDefaults); break;
    case 4: Apply(c, kResetStages, kOpaqueVertexColour); break;
    case 5: Apply(c, kResetStages, kDestAlphaBlend); break;
    case 6: Apply(c, kResetStages, kAlphaBlend); break;
    default: break;
  }
  Ret(c, 1);
}

// 0x10938FE0 SetPassPresetAfterZ(pass): 1-2 z-equal, 3 z-equal specular,
// 4-6 no z write; anything else none.
extern "C" void t3r_ovr_preset_select_after_z(Ctx* c) {
  ClearPassField();
  switch (Arg(c, 0)) {
    case 1:
    case 2: Apply(c, kResetStages, kZEqualNoWrite); break;
    case 3: Apply(c, kResetStagesLodBias, kZEqualSpecular); break;
    case 4:
    case 5:
    case 6: Apply(c, kResetStages, kNoZWrite); break;
    default: break;
  }
  Ret(c, 1);
}

// 0x10938B30 RenderState::Preset2D(bool blend): no z, unlit, one textured
// stage modulated by the vertex colour, then the cached material
// (RenderState +0x6B8).
extern "C" void t3r_ovr_preset_2d(Ctx* c) {
  const uint32_t self = c->ecx;
  const bool blend = R8(c->esp + 4u) != 0;
  Call(c, kResetStages);
  r::SetRenderState(kStencilEnable, 0);
  r::SetRenderState(kZEnable, 0);
  r::SetRenderState(kCullMode, 1);
  r::SetRenderState(kLighting, 0);
  r::SetRenderState(kColorVertex, 1);
  r::SetTextureStageState(0, kTexCoordIndex, 0);
  r::SetTextureStageState(0, kTextureTransformFlags, 0);
  r::SetTextureStageState(0, kAddressU, 3);
  r::SetTextureStageState(0, kAddressV, 3);
  r::SetTextureStageState(0, kColorArg1, 2);
  r::SetTextureStageState(0, kColorArg2, 0);
  r::SetTextureStageState(0, kColorOp, 4);
  r::SetTextureStageState(0, kMinFilter, 2);
  r::SetTextureStageState(0, kMagFilter, 2);
  r::SetTextureStageState(0, kMipFilter, 2);
  r::SetTextureStageState(1, kColorOp, 1);
  r::SetTextureStageState(1, kAlphaOp, 1);
  r::SetTextureStageState(0, kAlphaArg1, 2);
  r::SetTextureStageState(0, kAlphaArg2, 0);
  if (blend) {
    r::SetRenderState(kAlphaBlendEnable, 1);
    r::SetRenderState(kSrcBlend, 5);
    r::SetRenderState(kDestBlend, 6);
    r::SetRenderState(kAlphaTestEnable, 1);
    r::SetRenderState(kAlphaRef, 1);
    r::SetRenderState(kAlphaFunc, 5);
    r::SetTextureStageState(0, kAlphaOp, 4);
    r::SetRenderState(kColorWriteEnable, 0xF);
  } else {
    r::SetRenderState(kAlphaTestEnable, 0);
    r::SetTextureStageState(0, kAlphaOp, 3);
    r::SetRenderState(kColorWriteEnable, 7);
  }
  r::SetMaterial(T3R_PTR(self + 0x6B8u));
  Ret(c, 1);
}
