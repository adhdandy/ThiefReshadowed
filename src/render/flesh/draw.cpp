// The geometry draws: one batch of a BSP triangle group, a static mesh or a
// character (BlendMesh), and the z-fail shadow volumes of each, as native
// replacements that draw through render:: (portable). See
// docs/RENDERER_MAP.md, "Geometry and draw records".
//
// The statistics, the vertex-buffer objects' virtual methods and the
// state cache's SetIndices are still the game's (guest calls), in the same
// order as in the original.

#include <cstdint>

#include "render/device.h"
#include "render/flesh/guest.h"

namespace {
using namespace t3r::flesh;
namespace r = t3r::render;

// A batch record (36 bytes) of BSP groups and static meshes.
namespace batch {
constexpr uint32_t kSize = 36;
constexpr uint32_t kMaterial = 0x04;
constexpr uint32_t kPrimCount = 0x0C;
constexpr uint32_t kMinIndex = 0x10;
constexpr uint32_t kNumVertices = 0x14;
constexpr uint32_t kStartIndex = 0x18;
constexpr uint32_t kStrip = 0x20;
}  // namespace batch

namespace material {
constexpr uint32_t kVisible = 0x4D;     // bool
constexpr uint32_t kAlphaTest = 0x28C;  // bool
constexpr uint32_t kAlphaRef = 0x290;
}  // namespace material

// Vertex-buffer objects: virtual Bind(0) at +0x20, BaseVertex() at +0x24.
constexpr uint32_t kVbBind = 0x20, kVbBaseVertex = 0x24;
constexpr uint32_t kPassFog = 6;
// Which of the per-character vertex buffers is current.
constexpr uint32_t kBlendBufferIndex = 0x10F2C720u;
// Set: static meshes cast no shadow volumes.
constexpr uint32_t kNoMeshShadows = 0x10F2C729u;

// Alpha test for a batch (GREATER than the material's reference) or off.
void AlphaTest(uint32_t mat, bool on) {
  if (on) {
    r::SetRenderState(r::kRsAlphaTestEnable, 1u);
    r::SetRenderState(r::kRsAlphaRef, R32(mat + material::kAlphaRef));
    r::SetRenderState(r::kRsAlphaFunc, r::kCmpGreater);
  } else {
    r::SetRenderState(r::kRsAlphaTestEnable, 0u);
  }
}

void DrawBatch(uint32_t rec) {
  r::DrawIndexed(R32(rec + batch::kStrip) ? r::kTriangleStrip : r::kTriangleList, R32(rec + batch::kMinIndex),
                 R32(rec + batch::kNumVertices), R32(rec + batch::kStartIndex), R32(rec + batch::kPrimCount));
}

// The per-pass triangle counter of a draw (pass types 1..6, see the map),
// from a kind's five counter ids: ambient, diffuse, material, specular, fog.
uint32_t PassCounter(uint32_t pass, const uint32_t (&ids)[5]) {
  switch (pass) {
    case 1: case 2: return ids[0];
    case 3: return ids[1];
    case 4: return ids[2];
    case 5: return ids[3];
    case 6: return ids[4];
    default: return 0;
  }
}

// One shadow volume, z-fail: back faces increment where the depth test
// fails, then front faces decrement. Not both in one draw: the count stops at
// 0 between the volumes, and many are open (a wall of one side), so that a
// volume that only decrements must not take away from the next one.
template <typename DrawFn, typename StatFn>
void ShadowVolume(DrawFn draw, StatFn stats) {
  r::SetRenderState(r::kRsCullMode, r::kCullCcw);
  r::SetRenderState(r::kRsStencilZFail, r::kStencilIncrSat);
  draw();
  stats();
  r::SetRenderState(r::kRsCullMode, r::kCullCw);
  r::SetRenderState(r::kRsStencilZFail, r::kStencilDecrSat);
  draw();
  stats();
}
}  // namespace

// 0x109428A0 BSP TriangleGroup::Draw(pass, batch), __thiscall.
extern "C" void t3r_ovr_bsp_draw(Ctx* c) {
  static constexpr uint32_t kIds[5] = {0x10EFF4C4u, 0x10EFF4C8u, 0x10EFF4D0u, 0x10EFF4CCu, 0x10EFF4D4u};
  const uint32_t self = c->ecx;
  const auto index = static_cast<int32_t>(Arg(c, 1));
  const uint32_t pass = Arg(c, 0);
  if (R32(self + 0xE4u) && index < static_cast<int32_t>(R32(self + 0xF0u)) && R32(self + 0x164u) &&
      R32(self + 0x168u)) {
    const uint32_t rec = R32(self + 0x130u) + static_cast<uint32_t>(index) * batch::kSize;
    if (R8(R32(rec + batch::kMaterial) + material::kVisible)) {
      if (const uint32_t id = PassCounter(pass, kIds)) AddStat(c, id, R32(rec + batch::kPrimCount));
      AddStat(c, 0x10EFF4BCu, R32(rec + batch::kPrimCount));
      const uint32_t mat = R32(rec + batch::kMaterial);
      AlphaTest(mat, R8(mat + material::kAlphaTest) && pass != kPassFog);
      DrawBatch(rec);
    }
  }
  Ret(c, 2);
}

// 0x10954B20 static mesh Draw(pass, batch, context), __thiscall. The
// context's virtual +0x1C(batch) gives the batch's Material**.
extern "C" void t3r_ovr_mesh_draw(Ctx* c) {
  static constexpr uint32_t kIds[5] = {0x10EFF7F0u, 0x10EFF7F4u, 0x10EFF7FCu, 0x10EFF7F8u, 0x10EFF800u};
  const uint32_t self = c->ecx;
  const auto index = static_cast<int32_t>(Arg(c, 1));
  const uint32_t pass = Arg(c, 0), ctx = Arg(c, 2);
  if (R32(self + 4u) && index < static_cast<int32_t>(R32(self + 0x10u)) && R32(self + 0x28u) &&
      R32(ctx + 0x114u)) {
    const uint32_t rec = R32(self + 0x30u) + static_cast<uint32_t>(index) * batch::kSize;
    const uint32_t matRef = Virtual(c, ctx, 0x1Cu, static_cast<uint32_t>(index));
    if (matRef && R32(matRef) && R8(R32(matRef) + material::kVisible)) {
      AlphaTest(R32(matRef), R8(R32(matRef) + material::kAlphaTest) && pass != kPassFog);
      Virtual(c, R32(self + 0x28u), kVbBind, 0u);
      const uint32_t base = Virtual(c, R32(self + 0x28u), kVbBaseVertex);
      CachedSetIndices(c, R32(self + 0x2Cu), base);
      if (const uint32_t id = PassCounter(pass, kIds)) AddStat(c, id, R32(rec + batch::kPrimCount));
      AddStat(c, 0x10EFF7E8u, R32(rec + batch::kPrimCount));
      DrawBatch(rec);
    }
  }
  Ret(c, 3);
}

// 0x1094EAF0 BlendMesh::Draw(pass, batch), __thiscall: a character. The
// current LOD (+0x108 array of 40-byte entries, +0x110 the index) holds the
// vertex count (+0) and the batches (+0x10, 12 bytes: index count, material
// index into +0xFC, index buffer); counts +0x14. Alpha test applies in
// every pass here, fog included.
extern "C" void t3r_ovr_blendmesh_draw(Ctx* c) {
  static constexpr uint32_t kIds[5] = {0x10EFF6C8u, 0x10EFF6CCu, 0x10EFF6D4u, 0x10EFF6D0u, 0x10EFF6D8u};
  const uint32_t self = c->ecx;
  const auto index = static_cast<int32_t>(Arg(c, 1));
  const uint32_t pass = Arg(c, 0);
  const uint32_t lod = R32(self + 0x108u) + R32(self + 0x110u) * 40u;
  if (index < static_cast<int32_t>(R32(lod + 0x14u))) {
    const uint32_t rec = R32(lod + 0x10u) + static_cast<uint32_t>(index) * 12u;
    const uint32_t materials = R32(self + 0xFCu);
    if (R8(R32(R32(materials + R32(rec + 4u) * 4u)) + material::kVisible)) {
      const uint32_t tris = static_cast<uint32_t>(static_cast<int32_t>(R32(rec)) / 3);
      if (const uint32_t id = PassCounter(pass, kIds)) AddStat(c, id, tris);
      AddStat(c, 0x10EFF6C0u, tris);
      const uint32_t mat = R32(R32(R32(self + 0xFCu) + R32(rec + 4u) * 4u));
      AlphaTest(mat, R8(mat + material::kAlphaTest) != 0);
      const uint32_t vb = R32(self + R32(kBlendBufferIndex) * 4u + 0xE8u);
      const uint32_t base = Virtual(c, vb, kVbBaseVertex);
      CachedSetIndices(c, R32(rec + 8u), base);
      const uint32_t lodNow = R32(self + 0x108u) + R32(self + 0x110u) * 40u;
      r::DrawIndexed(r::kTriangleList, 0u, R32(lodNow), 0u, tris);
    }
  }
  Ret(c, 2);
}

// 0x10942A30 BSP TriangleGroup shadow volume (one argument, unused):
// vertex buffer object +0xF4, index buffer +0xF8, draw parameters
// +0x100 (count), +0x104, +0x108, +0x10C, +0x124 (strip).
extern "C" void t3r_ovr_bsp_shadow(Ctx* c) {
  const uint32_t self = c->ecx;
  if (R32(self + 0xF4u) && R32(self + 0xF8u)) {
    Virtual(c, R32(self + 0xF4u), kVbBind, 0u);
    const uint32_t base = Virtual(c, R32(self + 0xF4u), kVbBaseVertex);
    CachedSetIndices(c, R32(self + 0xF8u), base);
    ShadowVolume(
        [&] {
          r::DrawIndexed(R32(self + 0x124u) ? r::kTriangleStrip : r::kTriangleList, R32(self + 0x108u),
                         R32(self + 0x104u), R32(self + 0x10Cu), R32(self + 0x100u));
        },
        [&] {
          AddStat(c, 0x10EFF4BCu, R32(self + 0x100u));
          AddStat(c, 0x10EFF4C0u, R32(self + 0x100u));
        });
  }
  Ret(c, 1);
}

// 0x10DCA8B0 static mesh shadow volume (one argument, unused). Copies the
// shadow mesh's (+0x108) buffers and counts into the object first, as the
// original does.
extern "C" void t3r_ovr_mesh_shadow(Ctx* c) {
  const uint32_t self = c->ecx;
  const uint32_t src = R32(self + 0x108u);
  if (src) {
    W32(self + 0x114u, R32(src + 0x2Cu));
    W32(self + 0x110u, R32(src + 0x24u));
    W32(self + 0x10Cu, R32(src + 0x20u));
    W32(self + 0x100u, R32(src + 0x30u));
    W32(self + 0x118u, R32(src + 0x14u));
    W32(self + 0x11Cu, R32(src + 0x18u));
    W32(self + 0x120u, R32(src + 0x1Cu));
    if (R32(self + 0x110u) && R32(self + 0x10Cu) && !R8(kNoMeshShadows)) {
      const uint32_t count = R32(self + 0x11Cu), vertices = R32(self + 0x120u);
      Virtual(c, R32(self + 0x10Cu), kVbBind, 0u);
      const uint32_t base = Virtual(c, R32(self + 0x10Cu), kVbBaseVertex);
      CachedSetIndices(c, R32(self + 0x110u), base);
      ShadowVolume(
          [&] {
            const uint32_t m = R32(self + 0x108u);
            r::DrawIndexed(R32(m + 0x3Cu) ? r::kTriangleStrip : r::kTriangleList, R32(m + 0x44u), vertices,
                           R32(m + 0x48u), count);
          },
          [&] {
            AddStat(c, 0x10EFF7ECu, count);
            AddStat(c, 0x10EFF7E8u, count);
          });
    }
  }
  Ret(c, 1);
}

// 0x1094EC90 BlendMesh shadow volume (one argument, unused): the current
// LOD's shadow index buffer (+0x18), vertex count (+0x20) and triangle count
// (+0x24); the current shadow vertex buffer +0x114[index]; +0x15C strip.
extern "C" void t3r_ovr_blendmesh_shadow(Ctx* c) {
  const uint32_t self = c->ecx;
  auto lod = [&] { return R32(self + 0x108u) + R32(self + 0x110u) * 40u; };
  auto vb = [&] { return R32(self + R32(kBlendBufferIndex) * 4u + 0x114u); };
  if (R32(lod() + 0x18u) && vb()) {
    Virtual(c, vb(), kVbBind, 0u);
    const uint32_t base = Virtual(c, vb(), kVbBaseVertex);
    CachedSetIndices(c, R32(lod() + 0x18u), base);
    ShadowVolume(
        [&] {
          r::DrawIndexed(R32(self + 0x15Cu) ? r::kTriangleStrip : r::kTriangleList, 0u, R32(lod() + 0x20u), 0u,
                         R32(lod() + 0x24u));
        },
        [&] {
          AddStat(c, 0x10EFF6C0u, R32(lod() + 0x24u));
          AddStat(c, 0x10EFF6C4u, R32(lod() + 0x24u));
        });
  }
  Ret(c, 1);
}
