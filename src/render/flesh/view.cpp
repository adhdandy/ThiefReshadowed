// Starting a view: the camera's transforms and the default render and
// texture-stage states every view begins from, and the state cache's
// invalidation, as native replacements over render:: (portable). See
// docs/RENDERER_MAP.md, "State cache object".

#include <cstdint>
#include <cstring>

#include "render/device.h"
#include "render/flesh/guest.h"
#include "runtime/recomp.h"

namespace {
using namespace t3r::flesh;
namespace r = t3r::render;

// RenderState fields.
namespace rs {
constexpr uint32_t kTextures = 0x1C;  // stage textures, 8
constexpr uint32_t kStream = 0x0C, kStride = 0x10, kIndices = 0x14;
constexpr uint32_t kVsConsts = 0x2C;     // 96 float4
constexpr uint32_t kPsConsts = 0x62C;    // 8 float4
constexpr uint32_t kPixelShader = 0x6AC, kVertexShader = 0x6B0;
constexpr uint32_t kWorld = 0x6FC;       // matrix
constexpr uint32_t kProjection = 0x73C;  // matrix
constexpr uint32_t kSavedWorld = 0x77C;  // matrix
constexpr uint32_t kView = 0x7BC;        // matrix
constexpr uint32_t kViewport = 0x7FC;    // 6 dwords, the camera's
}  // namespace rs
// The camera's viewport, projection and view (its getters 0x1091E410,
// 0x1091E3E0, 0x1091E3F0 return these fields).
constexpr uint32_t kCamViewport = 0x164, kCamProjection = 0x64, kCamView = 0xE4;

// D3DTS_*
constexpr uint32_t kTsView = 2, kTsProjection = 3, kTsWorld = 256;
// The engine's filter and anisotropy settings, globals.
constexpr uint32_t kFilterSetting = 0x10EFEFB8u, kAnisotropySetting = 0x10EFEFB4u;

struct State {
  uint32_t state, value;
};
// D3DRS_* defaults, in the originals' order.
constexpr State kViewStates[] = {
    {52, 0},   {27, 0},  {15, 0},  {24, 4},   {25, 5},   {19, 2},   {20, 1},  {7, 1},
    {14, 1},   {23, 2},  {22, 3},  {8, 3},    {9, 2},    {137, 0},  {26, 0},  {141, 1},
    {29, 0},   {47, 0},  {143, 0}, {40, 0},   {139, 0xFFFFFFFFu},   {171, 1}, {60, 0},
    {168, 0xF}, {140, 0}, {28, 0}, {35, 0},   {48, 0},
};
constexpr State kPlainViewStates[] = {
    {52, 0},  {27, 0},  {15, 0},  {24, 0},  {25, 8},  {7, 1},   {14, 1},   {23, 4},
    {47, 0},  {22, 3},  {8, 3},   {9, 2},   {137, 0}, {141, 1}, {26, 1},   {29, 0},
    {143, 0}, {28, 0},  {35, 0},  {48, 0},  {40, 0},  {139, 0}, {60, 0},   {171, 1},
    {168, 0xF},
};

// D3DTSS_* per stage; kStageIndex: the stage's own number, kFilter /
// kAnisotropy: the settings above.
constexpr uint32_t kStageIndex = 0xFFFFFF01u, kFilter = 0xFFFFFF02u, kAnisotropy = 0xFFFFFF03u;
constexpr State kViewStages[] = {
    {11, kStageIndex}, {24, 0}, {15, 0}, {2, 2}, {3, 0}, {1, 1}, {5, 2}, {6, 0}, {4, 1},
    {19, 0xBF800000u}, {21, kAnisotropy}, {18, 2}, {17, kFilter}, {16, kFilter}, {13, 1}, {14, 1},
};
constexpr State kPlainViewStages[] = {
    {11, kStageIndex}, {24, 0}, {15, 0}, {2, 2}, {3, 0}, {1, 1}, {5, 2}, {6, 0}, {4, 1},
    {19, 0xBF800000u}, {18, 2}, {17, 2}, {16, 2}, {13, 1}, {14, 1},
};

template <size_t N>
void RenderStates(const State (&states)[N]) {
  for (const State& s : states) r::SetRenderState(s.state, s.value);
}
template <size_t N>
void StageStates(const State (&states)[N]) {
  for (uint32_t stage = 0; stage < 4; ++stage) {
    for (const State& s : states) {
      uint32_t v = s.value;
      if (v == kStageIndex) v = stage;
      else if (v == kFilter) v = R32(kFilterSetting);
      else if (v == kAnisotropy) v = R32(kAnisotropySetting);
      r::SetTextureStageState(stage, s.state, v);
    }
    r::SetRenderState(128u + stage, 8u);  // WRAPn
  }
}

void Matrix(uint32_t type, uint32_t at) { r::SetTransform(type, T3R_PTR(at)); }

// 0x10936A60's body: all shader constants unknown (-100.0), the default
// vertex shader (D3DFVF_XYZ) and no pixel shader, then both shaders
// unknown to the cache.
void Invalidate(uint32_t self) {
  for (uint32_t a = self + rs::kVsConsts; a < self + rs::kVsConsts + 96u * 16u; a += 4) W32(a, 0xC2C80000u);
  for (uint32_t a = self + rs::kPsConsts; a < self + rs::kPsConsts + 8u * 16u; a += 4) W32(a, 0xC2C80000u);
  if (HaveDevice()) {
    r::SetVertexShader(2u);
    r::SetPixelShader(0u);
  }
  W32(self + rs::kPixelShader, 0xFFFFFFFFu);
  W32(self + rs::kVertexShader, 0xFFFFFFFFu);
}
// 0x1091EF90's body: stages 0..3 without a texture.
void UnbindTextures(uint32_t self) {
  for (uint32_t stage = 0; stage < 4; ++stage) {
    W32(self + rs::kTextures + 4u * stage, 0u);
    if (HaveDevice()) r::SetTexture(stage, 0u);
  }
}
void ForgetStreams(uint32_t self) {
  W32(self + rs::kStream, 0u);
  W32(self + rs::kStride, 0u);
  W32(self + rs::kIndices, 0u);
}
}  // namespace

// 0x10936A60 RenderState::Invalidate().
extern "C" void t3r_ovr_rs_invalidate(Ctx* c) {
  Invalidate(c->ecx);
  Ret(c, 0);
}

// 0x1091EF90 RenderState::UnbindTextures().
extern "C" void t3r_ovr_rs_unbind_textures(Ctx* c) {
  UnbindTextures(c->ecx);
  Ret(c, 0);
}

// 0x109377D0 RenderState::BeginView(camera): the camera's viewport,
// projection and view into the cache (the world matrix saved to +0x77C),
// all three transforms, the default states; then, device or not, the
// cache invalidated and vertex constant 0 = (0, 0.5, 1, 2).
extern "C" void t3r_ovr_rs_begin_view(Ctx* c) {
  const uint32_t self = c->ecx, camera = Arg(c, 0);
  if (HaveDevice()) {
    std::memcpy(T3R_PTR(self + rs::kViewport), T3R_PTR(camera + kCamViewport), 6 * 4);
    std::memcpy(T3R_PTR(self + rs::kProjection), T3R_PTR(camera + kCamProjection), 64);
    std::memcpy(T3R_PTR(self + rs::kView), T3R_PTR(camera + kCamView), 64);
    std::memcpy(T3R_PTR(self + rs::kSavedWorld), T3R_PTR(self + rs::kWorld), 64);
    Matrix(kTsProjection, self + rs::kProjection);
    Matrix(kTsView, self + rs::kView);
    Matrix(kTsWorld, self + rs::kWorld);
    RenderStates(kViewStates);
    StageStates(kViewStages);
  }
  Invalidate(self);
  UnbindTextures(self);
  ForgetStreams(self);
  // Through the cache's setter (0x10937140, native), which writes only
  // while a vertex shader is set.
  c->esp -= 16u;
  const uint32_t at = c->esp;
  const float consts[4] = {0.0f, 0.5f, 1.0f, 2.0f};
  std::memcpy(T3R_PTR(at), consts, sizeof consts);
  Method(c, self, 0x10937140u, 0u, at);
  c->esp += 16u;
  Ret(c, 1);
}

// 0x10937C70 RenderState::BeginPlainView(): every transform the cache's
// world matrix, and the plain defaults (linear filtering, no
// anisotropy); nothing without a device.
extern "C" void t3r_ovr_rs_begin_plain_view(Ctx* c) {
  const uint32_t self = c->ecx;
  if (HaveDevice()) {
    Matrix(kTsWorld, self + rs::kWorld);
    Matrix(kTsView, self + rs::kWorld);
    Matrix(kTsProjection, self + rs::kWorld);
    RenderStates(kPlainViewStates);
    StageStates(kPlainViewStages);
    Invalidate(self);
    UnbindTextures(self);
    ForgetStreams(self);
  }
  Ret(c, 0);
}
