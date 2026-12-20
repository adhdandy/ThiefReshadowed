#pragma once
// Shader model 1 (vs.1.0/1.1, ps.1.1–1.3) bytecode to SPIR-V for Vulkan:
// the game's 83 shaders (docs/VULKAN_BACKEND.md, "Shaders"). Portable.
//
// SM1 has no flow control, so the translation is straight-line SSA: each
// register is a SPIR-V value, rewritten on every write. Co-issued pixel
// instructions read the registers as they were before their pair.
//
// Interface (descriptor set 0):
//   binding 0  vertex constants: uniform block { vec4 c[96]; vec4 fixup; }.
//              The position is written as oPos + fixup * oPos.w, for a
//              clip-space adjustment (zw = 0). The tracker leaves it zero:
//              it puts Direct3D's half-pixel offset in the viewport.
//   binding 1  pixel constants: uniform block { vec4 c[8]; vec4 misc; },
//              misc.x = the alpha-test reference (0..255), misc.yzw =
//              the fog colour.
//   binding 2+n  stage n's texture (combined image sampler), n = 0..3.
// Vertex inputs: vN at location N. Between the stages: oD0/oD1 = v0/v1 at
// locations 0/1, oTn = tn's coordinates at location 2+n. The vertex shader
// always writes locations 0..5 (zero when the shader doesn't), and the fog
// factor (oFog.x, 1 = no fog when the shader doesn't write it) as a float
// at location 10.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace t3r::render::sm1 {

enum : uint32_t {
  kBindingVertexConstants = 0,
  kBindingPixelConstants = 1,
  kBindingTexture0 = 2,
  kVertexConstants = 96,
  kPixelConstants = 8,
  kStages = 4,
  kLocationColor0 = 0,
  kLocationTexCoord0 = 2,
  kLocationFog = 10,
};

enum class TextureKind : uint8_t { k2D, kCube };

// The pipeline state a translation depends on (part of the shader key).
struct Options {
  // What each stage's texture is (pixel shaders).
  TextureKind texture[kStages] = {TextureKind::k2D, TextureKind::k2D, TextureKind::k2D, TextureKind::k2D};
  // D3DCMPFUNC of the alpha test (pixel shaders); 8 = ALWAYS = no test.
  uint8_t alphaFunc = 8;
  // D3DSHADE_FLAT: the colours are not interpolated (both stages).
  bool flatColors = false;
  // Vertex fog (FOGENABLE, table mode NONE): the pixel shader's colour goes
  // toward the fog colour by the interpolated fog factor.
  bool fog = false;
};

// Translates one shader (version token through the end token). On failure
// returns false with a message; `words` may include a trailing end token.
bool Translate(const uint32_t* code, size_t words, const Options& options, std::vector<uint32_t>* spirv,
               std::string* error);

}  // namespace t3r::render::sm1
