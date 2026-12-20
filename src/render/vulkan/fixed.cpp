// Fixed-function emulation (see fixed.h).
#include "render/vulkan/fixed.h"

namespace t3r::render::vk::fixed {
namespace {

// SM1 tokens.
enum : uint32_t { kTemp = 0, kInput = 1, kConst = 2, kTexture = 3, kRastOut = 4, kAttrOut = 5, kTexCoordOut = 6 };
enum : uint32_t {
  kMov = 1, kAdd = 2, kSub = 3, kMad = 4, kMul = 5, kRcp = 6, kDp3 = 8, kLrp = 0x12, kM4x4 = 0x14, kDef = 0x51,
  kTex = 0x42, kEnd = 0xFFFF,
};
enum : uint32_t { kModNone = 0, kModBias = 2, kModSign = 4, kModComp = 6 };
constexpr uint32_t kIdentity = 0xE4, kReplicateW = 0xFF, kReplicateX = 0x00;

uint32_t Dst(uint32_t type, uint32_t reg, uint32_t mask = 0xF, uint32_t shift = 0) {
  return 0x80000000u | ((type & 7) << 28) | (shift << 24) | (mask << 16) | reg;
}
uint32_t Src(uint32_t type, uint32_t reg, uint32_t swizzle = kIdentity, uint32_t mod = kModNone) {
  return 0x80000000u | ((type & 7) << 28) | (mod << 24) | (swizzle << 16) | reg;
}
uint32_t Mod(uint32_t src) { return (src >> 24) & 0xF; }
uint32_t WithMod(uint32_t src, uint32_t mod) { return (src & ~(0xFu << 24)) | (mod << 24); }

// D3DVSD.
constexpr uint32_t kStream0 = 0x20000000u, kDeclEnd = 0xFFFFFFFFu;
uint32_t Reg(uint32_t reg, uint32_t type) { return 0x40000000u | (type << 16) | reg; }
uint32_t Skip(uint32_t dwords) { return 0x50000000u | (dwords << 16); }
enum : uint32_t { kFloat1 = 0, kFloat2 = 1, kFloat3 = 2, kFloat4 = 3, kColor = 4 };

// FVF.
enum : uint32_t {
  kFvfPositionMask = 0x00E, kFvfXyz = 0x002, kFvfXyzRhw = 0x004, kFvfNormal = 0x010, kFvfPSize = 0x020,
  kFvfDiffuse = 0x040, kFvfSpecular = 0x080,
};
uint32_t TexCoordFloats(uint32_t fvf, uint32_t set) {
  static const uint32_t floats[4] = {2, 3, 4, 1};
  return floats[(fvf >> (16 + 2 * set)) & 3];
}

// D3DTSS / D3DTOP / D3DTA.
enum : uint32_t {
  kColorOp = 1, kColorArg1 = 2, kColorArg2 = 3, kAlphaOp = 4, kAlphaArg1 = 5, kAlphaArg2 = 6,
};
enum : uint32_t {
  kDisable = 1, kSelectArg1 = 2, kSelectArg2 = 3, kModulate = 4, kModulate2x = 5, kModulate4x = 6, kOpAdd = 7,
  kAddSigned = 8, kAddSigned2x = 9, kSubtract = 10, kBlendDiffuseAlpha = 12, kBlendTextureAlpha = 13,
  kBlendFactorAlpha = 14, kBlendCurrentAlpha = 16, kDotProduct3 = 24,
};
enum : uint32_t { kTaDiffuse = 0, kTaCurrent = 1, kTaTexture = 2, kTaTFactor = 3, kTaSpecular = 4 };
enum : uint32_t { kTaSelectMask = 0xF, kTaComplement = 0x10, kTaAlphaReplicate = 0x20 };

bool UsesTexture(uint32_t op, uint32_t arg1, uint32_t arg2) {
  if (op == kDisable) return false;
  if (op == kBlendTextureAlpha) return true;
  const bool one = op != kSelectArg2, two = op != kSelectArg1;
  return (one && (arg1 & kTaSelectMask) == kTaTexture) || (two && (arg2 & kTaSelectMask) == kTaTexture);
}

struct Combiner {
  std::vector<uint32_t>& code;
  uint32_t stage;
  uint32_t* unsupported;

  uint32_t Current() const { return stage == 0 ? Src(kInput, 0) : Src(kTemp, 0); }
  uint32_t Arg(uint32_t a) const {
    uint32_t src;
    switch (a & kTaSelectMask) {
      case kTaDiffuse: src = Src(kInput, 0); break;
      case kTaTexture: src = Src(kTexture, stage); break;
      case kTaTFactor: src = Src(kConst, kPsTextureFactor); break;
      case kTaSpecular: src = Src(kInput, 1); break;
      default: src = Current(); break;
    }
    if (a & kTaAlphaReplicate) src = (src & ~(0xFFu << 16)) | (kReplicateW << 16);
    if (a & kTaComplement) src = WithMod(src, kModComp);
    return src;
  }
  void Op(uint32_t op, std::initializer_list<uint32_t> tokens) {
    code.push_back(op);
    code.insert(code.end(), tokens);
  }
  static uint32_t Alpha(uint32_t src) { return (src & ~(0xFFu << 16)) | (kReplicateW << 16); }
  // Emits one stage's colour (mask 7) or alpha (mask 8) operation into r0.
  void Emit(uint32_t op, uint32_t a1, uint32_t a2, uint32_t mask) {
    const uint32_t s1 = Arg(a1), s2 = Arg(a2);
    switch (op) {
      case kSelectArg1: Op(kMov, {Dst(kTemp, 0, mask), s1}); return;
      case kSelectArg2: Op(kMov, {Dst(kTemp, 0, mask), s2}); return;
      case kModulate: Op(kMul, {Dst(kTemp, 0, mask), s1, s2}); return;
      case kModulate2x: Op(kMul, {Dst(kTemp, 0, mask, 1), s1, s2}); return;
      case kModulate4x: Op(kMul, {Dst(kTemp, 0, mask, 2), s1, s2}); return;
      case kOpAdd: Op(kAdd, {Dst(kTemp, 0, mask), s1, s2}); return;
      case kSubtract: Op(kSub, {Dst(kTemp, 0, mask), s1, s2}); return;
      case kAddSigned:
      case kAddSigned2x: {
        const uint32_t shift = op == kAddSigned2x ? 1 : 0;
        if (Mod(s2) == kModNone) {
          Op(kAdd, {Dst(kTemp, 0, mask, shift), s1, WithMod(s2, kModBias)});
        } else if (Mod(s1) == kModNone) {
          Op(kAdd, {Dst(kTemp, 0, mask, shift), WithMod(s1, kModBias), s2});
        } else {  // both modified: (a1 + a2) - 0.5 in two steps (c7 = 0.5)
          Op(kAdd, {Dst(kTemp, 1, mask), s1, s2});
          Op(kSub, {Dst(kTemp, 0, mask, shift), Src(kTemp, 1), Src(kConst, 7)});
        }
        return;
      }
      case kBlendDiffuseAlpha: Op(kLrp, {Dst(kTemp, 0, mask), Alpha(Src(kInput, 0)), s1, s2}); return;
      case kBlendTextureAlpha: Op(kLrp, {Dst(kTemp, 0, mask), Alpha(Src(kTexture, stage)), s1, s2}); return;
      case kBlendFactorAlpha: Op(kLrp, {Dst(kTemp, 0, mask), Alpha(Src(kConst, kPsTextureFactor)), s1, s2}); return;
      case kBlendCurrentAlpha: Op(kLrp, {Dst(kTemp, 0, mask), Alpha(Current()), s1, s2}); return;
      case kDotProduct3: {
        const uint32_t d1 = Mod(s1) == kModNone ? WithMod(s1, kModSign) : s1;
        const uint32_t d2 = Mod(s2) == kModNone ? WithMod(s2, kModSign) : s2;
        Op(kDp3, {Dst(kTemp, 0, 0xF), d1, d2});  // all four channels, alpha too
        return;
      }
      default:
        ++*unsupported;
        Op(kMul, {Dst(kTemp, 0, mask), s1, s2});
        return;
    }
  }
};

}  // namespace

uint32_t FvfStride(uint32_t fvf) {
  uint32_t bytes = 0;
  const uint32_t position = fvf & kFvfPositionMask;
  if (position == kFvfXyzRhw) bytes += 16;
  else if (position) bytes += 12 + (position == kFvfXyz ? 0 : (position - 4) / 2 * 4);  // XYZB1..5
  if (fvf & kFvfNormal) bytes += 12;
  if (fvf & kFvfPSize) bytes += 4;
  if (fvf & kFvfDiffuse) bytes += 4;
  if (fvf & kFvfSpecular) bytes += 4;
  const uint32_t sets = (fvf >> 8) & 0xF;
  for (uint32_t i = 0; i < sets && i < 8; ++i) bytes += TexCoordFloats(fvf, i) * 4;
  return bytes;
}

bool VertexShaderFor(uint32_t fvf, const uint32_t texCoordIndex[4], VertexProgram* out, std::string* error) {
  const uint32_t position = fvf & kFvfPositionMask;
  if (!position) {
    *error = "FVF without a position";
    return false;
  }
  const bool rhw = position == kFvfXyzRhw;
  auto& d = out->declaration;
  d = {kStream0};
  if (rhw) {
    d.push_back(Reg(0, kFloat4));
  } else {
    d.push_back(Reg(0, kFloat3));
    if (position != kFvfXyz) d.push_back(Skip((position - 4) / 2));  // blend weights
  }
  if (fvf & kFvfNormal) d.push_back(Skip(3));
  if (fvf & kFvfPSize) d.push_back(Skip(1));
  if (fvf & kFvfDiffuse) d.push_back(Reg(1, kColor));
  if (fvf & kFvfSpecular) d.push_back(Reg(2, kColor));
  const uint32_t sets = (fvf >> 8) & 0xF;
  if (sets > 8) {
    *error = "FVF texture count";
    return false;
  }
  for (uint32_t i = 0; i < sets; ++i) {
    // Registers past v15 can't be named; the stages read sets 0-3 at most.
    if (i < 4) d.push_back(Reg(3 + i, kFloat1 + TexCoordFloats(fvf, i) - 1));
    else d.push_back(Skip(TexCoordFloats(fvf, i)));
  }
  d.push_back(kDeclEnd);
  out->stride = FvfStride(fvf);

  auto& c = out->code;
  c = {0xFFFE0101u};
  if (rhw) {
    // Screen pixels back to clip space: ndc = xyz * scale + offset (w 1),
    // then times w = 1 / rhw.
    c.insert(c.end(), {kMad, Dst(kTemp, 0), Src(kInput, 0), Src(kConst, kVsScreenScale),
                       Src(kConst, kVsScreenOffset)});
    c.insert(c.end(), {kRcp, Dst(kTemp, 1, 1), Src(kInput, 0, kReplicateW)});
    c.insert(c.end(), {kMul, Dst(kRastOut, 0), Src(kTemp, 0), Src(kTemp, 1, kReplicateX)});
  } else {
    c.insert(c.end(), {kM4x4, Dst(kRastOut, 0), Src(kInput, 0), Src(kConst, kVsTransform)});
  }
  c.insert(c.end(), {kMov, Dst(kAttrOut, 0), (fvf & kFvfDiffuse) ? Src(kInput, 1) : Src(kConst, kVsWhite)});
  c.insert(c.end(), {kMov, Dst(kAttrOut, 1), (fvf & kFvfSpecular) ? Src(kInput, 2) : Src(kConst, kVsZero)});
  // Vertex fog with FOGVERTEXMODE NONE: the factor is the specular alpha.
  if (fvf & kFvfSpecular) c.insert(c.end(), {kMov, Dst(kRastOut, 1, 1), Src(kInput, 2, kReplicateW)});
  for (uint32_t s = 0; s < 4; ++s) {
    const uint32_t set = texCoordIndex[s] & 0xFFFF;
    if (set < sets && set < 4) c.insert(c.end(), {kMov, Dst(kTexCoordOut, s), Src(kInput, 3 + set)});
  }
  c.push_back(kEnd);
  return true;
}

std::vector<uint32_t> PixelShaderFor(const uint32_t (*tss)[32], uint32_t* unsupported) {
  std::vector<uint32_t> code = {0xFFFF0101u};
  // c7 = 0.5 for ADDSIGNED's two-step form.
  const uint32_t half = 0x3F000000u;
  code.insert(code.end(), {kDef, Dst(kConst, 7), half, half, half, half});
  uint32_t stages = 0;
  while (stages < 4 && tss[stages][kColorOp] != kDisable) ++stages;
  // All texture reads first (ps.1.1).
  for (uint32_t s = 0; s < stages; ++s) {
    const uint32_t* t = tss[s];
    if (UsesTexture(t[kColorOp], t[kColorArg1], t[kColorArg2]) ||
        UsesTexture(t[kAlphaOp], t[kAlphaArg1], t[kAlphaArg2]))
      code.insert(code.end(), {kTex, Dst(kTexture, s)});
  }
  if (stages == 0) {
    code.insert(code.end(), {kMov, Dst(kTemp, 0), Src(kInput, 0)});  // diffuse
  }
  for (uint32_t s = 0; s < stages; ++s) {
    const uint32_t* t = tss[s];
    Combiner cb{code, s, unsupported};
    cb.Emit(t[kColorOp], t[kColorArg1], t[kColorArg2], 0x7);
    if (t[kColorOp] == kDotProduct3) continue;  // it wrote alpha too
    if (t[kAlphaOp] != kDisable) cb.Emit(t[kAlphaOp], t[kAlphaArg1], t[kAlphaArg2], 0x8);
    else if (s == 0) code.insert(code.end(), {kMov, Dst(kTemp, 0, 0x8), Src(kInput, 0)});
  }
  code.push_back(kEnd);
  return code;
}

}  // namespace t3r::render::vk::fixed
