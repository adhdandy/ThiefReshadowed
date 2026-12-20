#pragma once
// Fixed-function emulation (milestone 3 of docs/RENDERER_REWRITE.md): SM1
// shaders generated from Direct3D 8's FVF and texture stage states, then
// translated like the game's own (sm1.h). Portable.
//
// What the game uses (docs/VULKAN_BACKEND.md, "Texture stage states" and
// "FVF draws"): no lighting, texgen or texture transforms; positions XYZ
// (through WORLD * VIEW * PROJECTION) or XYZRHW (screen pixels); diffuse,
// and up to four texture coordinate sets of 1-4 floats; up to four stages of
// DISABLE, SELECTARG1/2, MODULATE(2X/4X), ADD, ADDSIGNED(2X), SUBTRACT,
// the BLEND*ALPHA ops and DOTPRODUCT3, over DIFFUSE, CURRENT, TEXTURE,
// TFACTOR and SPECULAR with the COMPLEMENT and ALPHAREPLICATE modifiers.
//
// Not covered: FOGVERTEXMODE (the fog factor is the specular alpha),
// SPECULARENABLE's add, and ops the game never sets (they fall back to
// MODULATE and are reported).
#include <cstdint>
#include <string>
#include <vector>

namespace t3r::render::vk::fixed {

// Vertex constants of a generated vertex shader.
enum : uint32_t {
  kVsTransform = 0,  // c0-c3: the columns of WORLD * VIEW * PROJECTION
  kVsScreenScale = 4,   // c4: XYZRHW pixels to NDC, scale (2/w, -2/h, 1, 0)
  kVsScreenOffset = 5,  // c5: and offset (-1 - 2x/w, 1 + 2y/h, 0, 1)
  kVsWhite = 6,         // c6: (1, 1, 1, 1), the diffuse without one
  kVsZero = 7,          // c7: 0
};
// Pixel constants of a generated pixel shader.
enum : uint32_t { kPsTextureFactor = 0 };

struct VertexProgram {
  std::vector<uint32_t> declaration;  // D3DVSD tokens, stream 0
  std::vector<uint32_t> code;         // vs.1.1
  uint32_t stride = 0;                // the FVF's vertex size
};
// texCoordIndex: D3DTSS_TEXCOORDINDEX of stages 0-3 (pass-through only).
bool VertexShaderFor(uint32_t fvf, const uint32_t texCoordIndex[4], VertexProgram* out, std::string* error);
// The FVF's vertex size in bytes.
uint32_t FvfStride(uint32_t fvf);

// stageStates: the texture stage states of stages 0-3 (D3DTSS numbering).
// *unsupported counts ops that fell back to MODULATE.
std::vector<uint32_t> PixelShaderFor(const uint32_t (*stageStates)[32], uint32_t* unsupported);

}  // namespace t3r::render::vk::fixed
